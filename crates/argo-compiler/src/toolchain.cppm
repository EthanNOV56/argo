export module argo.toolchain;

import std;
import argo.fs;
import argo.process;
import argo.process.native;
import argo.toolchain.vs_env;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.toolchain`)
// Compiler toolchain abstraction. Supports Clang + libc++/MSVC STL (`ClangToolchain`),
// GCC 15+ + libstdc++ (`GccToolchain` in `argo.toolchain.gcc`), native MSVC
// (`MsvcToolchain` in `argo.toolchain.msvc`), and Clang-cl (`ClangClToolchain`
// in `argo.toolchain.clang_cl`).
// ---------------------------------------------------------------------------

export namespace argo::toolchain {

enum class BuildProfile {
    Debug,
    Release,
};

enum class DepfileFormat {
    Makefile,
    MsvcJson,
};

struct CompileOptions {
    BuildProfile profile = BuildProfile::Debug;
    int opt_level = 0; // Emits -O0 .. -O3 (or /Od, /O1, /O2 on MSVC)
    bool debug = true; // Emits -g (or /Z7 on MSVC) when true
    std::vector<std::string> flags = {};
    std::vector<std::string> include_dirs = {};
    std::vector<std::string> defines = {};
    std::vector<std::string> links = {};
    std::vector<std::string> link_dirs = {}; // Emits -L<dir> (or /LIBPATH:<dir>) at link time
    std::string target_triple = {};          // Cross/explicit target triple
    std::string wrapper = {};                // Opt-in compile wrapper (e.g. "sccache")
    bool pic = false;                        // Emits -fPIC for cdylib/shared libraries on POSIX
    std::string lto = {};                    // "" | "off" | "thin" | "fat"
    bool pgo_generate = false;               // Emits PGO instrumentation flags
    std::filesystem::path pgo_use = {};      // Emits PGO profile-use flag when non-empty
    std::filesystem::path depfile = {};       // Optional depfile output path
    std::vector<std::string> link_flags = {}; // Raw linker flags emitted at link time only
    std::vector<std::string> system_include_dirs = {}; // Emits -isystem / /external:I <dir>
    std::string cxx_standard = "c++23";                // C++ standard (c++11..c++26)
    std::string crt = {};                              // "" | "dynamic" | "static" (Windows CRT)
    std::filesystem::path lto_cache_dir = {};          // Optional ThinLTO incremental cache dir

    [[nodiscard]] static CompileOptions for_profile(BuildProfile profile);
};

// Returns `"-std=" + (opts.cxx_standard.empty() ? "c++23" : opts.cxx_standard)`.
[[nodiscard]] std::string cxx_std_flag(const CompileOptions& opts);

// Returns true for C++ standards supporting C++20 modules (C++20/23/26 and empty default).
[[nodiscard]] constexpr bool cxx_standard_supports_modules(std::string_view std_name) noexcept {
    if (std_name.empty()) {
        return true;
    }
    return std_name == "c++20" || std_name == "c++23" || std_name == "c++26" ||
           std_name == "c++2a" || std_name == "c++2b" || std_name == "c++2c" ||
           std_name == "gnu++20" || std_name == "gnu++23" || std_name == "gnu++26" ||
           std_name == "gnu++2a" || std_name == "gnu++2b" || std_name == "gnu++2c";
}

// Returns true for C++ standards supporting `import std;` (C++23/26 and empty default).
[[nodiscard]] constexpr bool
cxx_standard_supports_import_std(std::string_view std_name) noexcept {
    if (std_name.empty()) {
        return true;
    }
    return std_name == "c++23" || std_name == "c++26" || std_name == "c++2b" ||
           std_name == "c++2c" || std_name == "gnu++23" || std_name == "gnu++26" ||
           std_name == "gnu++2b" || std_name == "gnu++2c";
}

struct StdModulePaths {
    std::filesystem::path pcm;
    std::filesystem::path obj;
};

// Maps a C++23 module name (e.g. "std" or "argo.fs") to its precompiled BMI (.pcm/.gcm).
struct ModuleMapping {
    std::string name;
    std::filesystem::path pcm;
};

// Parsed target CPU and feature overrides from a compiler `-###` probe
// (`clang++ -###` or `g++ -###` with `-march=native` / `-mcpu=native` / `-mtune=native`).
struct NativeProbeResult {
    std::string target_cpu;
    std::string tune_cpu;
    // Ordered list of (feature_name, enabled) pairs reported by the compiler.
    std::vector<std::pair<std::string, bool>> features;
};

// Parses Linux `/proc/cpuinfo` text and returns one representative logical CPU
// index per distinct CPU feature/part cluster (e.g. P/E vs LP-E cores on hybrid
// x86 CPUs). Returns an empty vector on empty or unparseable input.
[[nodiscard]] std::vector<int>
select_representative_cpus_from_cpuinfo(std::string_view cpuinfo_text);

// Parses Linux `/proc/cpuinfo` text and returns the sorted list of CPU `flags` /
// `Features` tokens that are present on at least one logical CPU and absent from
// at least one other logical CPU (empty on homogeneous hosts).
[[nodiscard]] std::vector<std::string>
extract_divergent_cpuinfo_flags(std::string_view cpuinfo_text);

// Parses `clang++ -### -x c++ -c /dev/null -march=native` (or `-mcpu=native` /
// `-mtune=native`) output, extracting `-target-cpu`, `-tune-cpu`, and ordered
// `-target-feature +/-<feat>` entries from the `-cc1` invocation line.
[[nodiscard]] std::optional<NativeProbeResult>
parse_clang_native_probe(std::string_view stderr_text);

// Parses `g++ -### -x c++ -c /dev/null -march=native` (or `-mcpu=native` /
// `-mtune=native`) output, extracting `-march=`/`-mcpu=`, `-mtune=`, and
// `-m<feat>`/`-mno-<feat>` flags from the `cc1plus`/`cc1` invocation line.
[[nodiscard]] std::optional<NativeProbeResult>
parse_gcc_native_probe(std::string_view stderr_text);

// Computes deterministic, cross-cluster-safe canonical Clang flags replacing
// `raw_flag` (`-march=native`, `-mcpu=native`, or `-mtune=native`) across one or
// more probed CPU clusters. Any feature enabled on one cluster and disabled on
// another (or listed in `extra_divergent_cpuinfo_flags`) is explicitly disabled.
[[nodiscard]] std::vector<std::string> compute_canonical_clang_native_flags(
    std::span<const NativeProbeResult> probes, std::string_view raw_flag = "-march=native",
    std::span<const std::string> extra_divergent_cpuinfo_flags = {});

// Computes deterministic, cross-cluster-safe canonical GCC flags replacing
// `raw_flag` (`-march=native`, `-mcpu=native`, or `-mtune=native`) across one or
// more probed CPU clusters.
[[nodiscard]] std::vector<std::string> compute_canonical_gcc_native_flags(
    std::span<const NativeProbeResult> probes, std::string_view raw_flag = "-march=native",
    std::span<const std::string> extra_divergent_cpuinfo_flags = {});

class Toolchain;

// Resolves host-dependent `-march=native`, `-mcpu=native`, and `-mtune=native`
// flags in `opts.flags` into deterministic canonical flags via `toolchain` and
// `runner`. Zero-overhead fast path (0 subprocesses) when no native arch flag is
// present; resolved flags are cached in-process per `(compiler, target, flag)`.
[[nodiscard]] std::expected<CompileOptions, std::string>
canonicalize_native_arch_options(const CompileOptions& opts, const Toolchain& toolchain,
                                 argo::process::ProcessRunner& runner);

struct ClangConfig {
    std::string compiler = "clang++-21";
    std::filesystem::path std_cppm;
    // Optional fast linker passed via `-fuse-ld=<linker>` (e.g. "mold", "lld", or absolute path).
    std::string linker;
    // When true, `std.pcm`/`std.o` are stored in the shared global cache directory
    // (`$ARGO_CACHE_DIR`, `%LOCALAPPDATA%\argo\cache`, `$XDG_CACHE_HOME/argo`, or
    // `$HOME/.cache/argo`) with automatic fallback to project-local `target/<profile>/std`.
    bool use_global_std_cache = false;
    // True when targeting the Windows MSVC ABI with MSVC STL `std.ixx`.
    bool msvc_abi = false;
    // Isolated environment overrides (INCLUDE, LIB, PATH, etc.) when VS env was
    // discovered outside an active Developer Shell.
    std::map<std::string, std::string> env_overrides = {};
    // Static archiver executable for Windows MSVC ABI (`llvm-lib`, `lib`, or `llvm-ar`).
    std::string archiver = {};
};

// Locates `std.cppm` for libc++ and auto-detects the fastest available linker
// (`mold` > `lld` > system default `ld`).
[[nodiscard]] std::expected<ClangConfig, std::string> discover_clang_config();

inline constexpr std::uintmax_t kDefaultStdCacheMaxBytes = 512ULL * 1024ULL * 1024ULL;

struct StdCachePruneStats {
    std::size_t removed_entries = 0;
    std::uintmax_t freed_bytes = 0;
};

// Resolves the global `std/` BMI cache root directory (`<cache_root>/std`), or
// returns an empty path when caching is disabled (`ARGO_CACHE_DIR=off|none|0`).
[[nodiscard]] std::filesystem::path resolve_std_cache_root();

// Returns the configured max byte budget for the global `std/` BMI cache
// (defaults to 512 MiB; overridable via `ARGO_STD_CACHE_MAX_MB`, `0` disables pruning).
[[nodiscard]] std::uintmax_t resolve_std_cache_max_bytes();

// Updates the last-use timestamp on a cached `std/` entry directory (best-effort).
void touch_std_cache_entry(const std::filesystem::path& entry_dir) noexcept;

// Evicts oldest `<fp>` directories under `cache_root` down to the 80% watermark
// whenever total size exceeds `max_bytes`, skipping `keep_dir` if non-empty.
[[nodiscard]] StdCachePruneStats
prune_std_cache(const std::filesystem::path& cache_root,
                std::uintmax_t max_bytes = kDefaultStdCacheMaxBytes,
                const std::filesystem::path& keep_dir = {});

// Removes all entries under `cache_root` and returns `(removed_entries, freed_bytes)`.
[[nodiscard]] StdCachePruneStats clear_std_cache(const std::filesystem::path& cache_root);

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

// Merges MSVC PGO `.pgc` count files into a `.pgd` database using `pgomgr.exe`.
// Accepts either a `.pgd` file (merging any sibling `*.pgc` files) or a directory
// containing a `.pgd` file and `*.pgc` files.
[[nodiscard]] std::expected<std::filesystem::path, std::string>
merge_msvc_pgo_profiles(const std::filesystem::path& raw_prof_path,
                        const std::filesystem::path& merged_pgd,
                        const std::map<std::string, std::string>& env_overrides,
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

// Shared internal helpers reused by concrete toolchain backends (Clang, GCC, MSVC, Clang-cl).
namespace detail {

enum class EffectiveCrt {
    DynamicDebug,
    DynamicRelease,
    StaticDebug,
    StaticRelease,
};

enum class ResponseFileSyntax {
    Windows, // Space-separated Windows/MSVC quoting (cl, link, lib, clang-cl, lld-link, llvm-lib)
    Gnu,     // GNU-style backslash-escaped quoting (clang++, g++, ar)
};

inline constexpr std::size_t kDefaultRspThreshold = 8192;

// Resolves effective Windows CRT mode from `opts.profile` and `opts.crt`.
[[nodiscard]] EffectiveCrt resolve_effective_crt(const CompileOptions& opts) noexcept;

// Returns `/MDd`, `/MD`, `/MTd`, or `/MT` for MSVC & clang-cl.
[[nodiscard]] std::string_view msvc_crt_flag(const CompileOptions& opts) noexcept;

// Returns `-fms-runtime-lib={dll_dbg,dll,static_dbg,static}` for Windows GNU-driver Clang.
[[nodiscard]] std::string_view clang_ms_runtime_flag(const CompileOptions& opts) noexcept;

// Returns compact fingerprint token `"MDd"`, `"MD"`, `"MTd"`, or `"MT"`.
[[nodiscard]] std::string_view crt_fingerprint_token(const CompileOptions& opts) noexcept;

// Returns true if `flags` already specifies an explicit `/MD*` or `/MT*` CRT switch.
[[nodiscard]] bool has_explicit_msvc_crt_flag(std::span<const std::string> flags) noexcept;

// Returns effective MSVC CRT fingerprint token ("MD", "MDd", "MT", "MTd"), honoring
// any explicit `/MD*` / `/MT*` / `-MD*` / `-MT*` override in `opts.flags`.
[[nodiscard]] std::string_view effective_msvc_crt_token(const CompileOptions& opts) noexcept;

// Returns true if `flag` is an explicit `/MD*` / `/MT*` / `-MD*` / `-MT*` CRT flag.
[[nodiscard]] bool is_msvc_crt_switch(std::string_view flag) noexcept;

// Returns true if `flag` is unconditionally emitted by MSVC / clang-cl `ensure_std_module`
// (`/nologo`, `/utf-8`, `/EHsc`, `/permissive-` and `-`-prefixed equivalents).
[[nodiscard]] bool is_msvc_unconditional_std_flag(std::string_view flag) noexcept;

// Returns true if `flags` already specifies `-fms-runtime-lib=*`.
[[nodiscard]] bool has_explicit_clang_ms_runtime_flag(std::span<const std::string> flags) noexcept;

// Returns effective `-fms-runtime-lib=*` switch, honoring any explicit override in `opts.flags`.
[[nodiscard]] std::string_view effective_clang_ms_runtime_flag(const CompileOptions& opts) noexcept;

// Removes `dir` if it exists and is completely empty (best-effort, non-fatal).
void remove_dir_if_empty(const std::filesystem::path& dir) noexcept;

// Resolves the ThinLTO incremental cache directory for `output_bin`, creating it
// best-effort when `opts.lto_cache_dir` is absolute or `output_bin`'s parent exists.
[[nodiscard]] std::filesystem::path
resolve_thinlto_cache_dir(const CompileOptions& opts, const std::filesystem::path& output_bin);

// Triggers best-effort LRU pruning of the global `std/` cache when `out_dir` resides
// directly inside `resolve_std_cache_root()`.
void maybe_auto_prune_global_std_cache(const std::filesystem::path& out_dir) noexcept;

// Returns true for compiler flags that affect Clang PCM / GCC GCM module
// configuration compatibility (floating-point/math, language/ABI dialect,
// target CPU/ISA, sanitizer, and stdlib hardening flags).
[[nodiscard]] bool is_pcm_compat_flag(std::string_view flag) noexcept;

// Returns true for MSVC/clang-cl flags that affect `.ifc`/`.pcm` BMI binary compatibility.
[[nodiscard]] bool is_msvc_bmi_compat_flag(std::string_view flag) noexcept;

// Returns true for bare preprocessor define names (`[build].defines`, without `-D`/`/D`)
// that affect MSVC STL `std.ixx` BMI compatibility or deprecation attributes.
[[nodiscard]] bool is_msvc_bmi_compat_define(std::string_view def) noexcept;

// Returns true for PCM-compatibility flags that are also codegen-safe when
// compiling an already-precompiled `.pcm` to `.o`/`.obj` (omits preprocessor `-D*`).
[[nodiscard]] bool is_pcm_codegen_flag(std::string_view flag) noexcept;

// Alias for `is_pcm_compat_flag` retained for ABI/sanitizer flag callers.
[[nodiscard]] bool is_abi_flag(std::string_view flag) noexcept;

// Auto-detects the fastest installed linker (`mold` > `lld` > default).
[[nodiscard]] std::string detect_fast_linker();

// Generates a thread-safe unique sibling temp path for atomic commits.
[[nodiscard]] std::filesystem::path make_unique_tmp_path(const std::filesystem::path& target);

// Estimates quoted Windows command-line length for `@rsp` spill decisions.
[[nodiscard]] std::size_t
estimate_command_line_length(std::span<const std::string> args) noexcept;

// Formats `args` as UTF-8 response-file content using `syntax`.
[[nodiscard]] std::string format_response_file(std::span<const std::string> args,
                                               ResponseFileSyntax syntax);

// Move-only RAII guard that deletes a spilled `.rsp` file on destruction.
class ScopedResponseFile {
  public:
    ScopedResponseFile() noexcept = default;
    explicit ScopedResponseFile(std::filesystem::path path) noexcept : path_(std::move(path)) {}
    ScopedResponseFile(const ScopedResponseFile&) = delete;
    ScopedResponseFile& operator=(const ScopedResponseFile&) = delete;
    ScopedResponseFile(ScopedResponseFile&& other) noexcept
        : path_(std::exchange(other.path_, {})) {}
    ScopedResponseFile& operator=(ScopedResponseFile&& other) noexcept {
        if (this != &other) {
            cleanup();
            path_ = std::exchange(other.path_, {});
        }
        return *this;
    }
    ~ScopedResponseFile() {
        cleanup();
    }

    [[nodiscard]] const std::filesystem::path& path() const noexcept {
        return path_;
    }

    [[nodiscard]] bool active() const noexcept {
        return !path_.empty();
    }

  private:
    void cleanup() noexcept {
        if (!path_.empty()) {
            std::error_code ec;
            std::filesystem::remove(path_, ec);
            path_.clear();
        }
    }

    std::filesystem::path path_;
};

// When `estimate_command_line_length(args) > threshold`, spills `args[preserve_prefix..]`
// to a unique UTF-8 `.rsp` file and returns `{args[0..preserve_prefix), "@" + rsp}` paired
// with an RAII cleanup guard. Otherwise returns `args` untouched with an inactive guard.
[[nodiscard]] std::expected<std::pair<std::vector<std::string>, ScopedResponseFile>, std::string>
maybe_spill_to_response_file(std::vector<std::string> args, ResponseFileSyntax syntax,
                             std::size_t threshold = kDefaultRspThreshold,
                             std::size_t preserve_prefix = 1,
                             const std::filesystem::path& rsp_dir_hint = {});

// Runs `args` via `runner`, prints captured diagnostics atomically, and checks exit code == 0.
[[nodiscard]] std::expected<void, std::string> run_checked(argo::process::ProcessRunner& runner,
                                                           std::vector<std::string> args,
                                                           std::string_view step_name);

// Extended `run_checked` supporting isolated `env_overrides` and automatic UTF-8 `@rsp`
// spilling when command-line length exceeds `kDefaultRspThreshold`.
[[nodiscard]] std::expected<void, std::string>
run_checked(argo::process::ProcessRunner& runner, std::vector<std::string> args,
            std::string_view step_name, const std::map<std::string, std::string>& env_overrides,
            bool allow_rsp_spill = false,
            ResponseFileSyntax rsp_syntax = ResponseFileSyntax::Windows,
            std::size_t preserve_prefix = 1);

// Prepends `opts.wrapper` as `argv[0]` when configured (compile invocations only).
void prepend_wrapper(std::vector<std::string>& args, const CompileOptions& opts);

// Appends `-L<dir>` for `opts.link_dirs`, raw `opts.link_flags`, and formatted
// library specs for `opts.links` (GNU/Clang driver link invocations).
void append_link_dirs_and_libs(std::vector<std::string>& args, const CompileOptions& opts,
                               bool msvc_abi = false);

// Appends `/LIBPATH:<dir>`, raw `opts.link_flags`, and `.lib` library specs for
// MSVC `link.exe` and `lld-link.exe` invocations.
void append_msvc_link_dirs_and_libs(std::vector<std::string>& args, const CompileOptions& opts);

// Normalizes `opts.lto` to `""`, `"thin"`, or `"fat"`.
[[nodiscard]] std::string_view normalize_lto_mode(std::string_view lto) noexcept;

// Returns true for C++-only GNU/Clang flags that must be stripped when compiling `.c` C17 sources.
[[nodiscard]] bool is_cpp_only_flag(std::string_view flag) noexcept;

// Returns true for C++-only MSVC/clang-cl flags that must be stripped when compiling `.c` sources.
[[nodiscard]] bool is_msvc_cpp_only_flag(std::string_view flag) noexcept;

// Appends `-MMD -MF <depfile>` when `depfile` is non-empty.
void append_depfile_flags(std::vector<std::string>& args, const std::filesystem::path& depfile);

// Returns true if `flag` is a host-dependent native architecture/tuning flag
// (`-march=native`, `-mcpu=native`, or `-mtune=native`).
[[nodiscard]] bool is_native_arch_flag(std::string_view flag) noexcept;

// Clears the in-process native-arch probe cache (primarily for unit/E2E tests).
void clear_native_arch_cache();

// Shared implementation used by `ClangToolchain` and `GccToolchain` to resolve
// `-march=native` / `-mcpu=native` / `-mtune=native` via cached `-###` probes.
[[nodiscard]] std::expected<CompileOptions, std::string> canonicalize_native_arch_options_impl(
    const CompileOptions& opts, std::string_view compiler, bool is_gcc,
    argo::process::ProcessRunner& runner,
    const std::map<std::string, std::string>& env_overrides = {});

// Returns a deterministic metadata + content digest token for `pgo_path`
// (regular `.profdata` file or GCC profile directory) so overwriting a profile
// in place automatically invalidates build/harness fingerprints.
[[nodiscard]] std::string pgo_profile_fingerprint_token(const std::filesystem::path& pgo_path);

} // namespace detail

// Abstract toolchain interface (analogous to a Rust `trait Toolchain`).
class Toolchain {
  public:
    virtual ~Toolchain() = default;

    // Returns the canonical toolchain identifier ("clang", "gcc", "msvc", "clang-cl").
    [[nodiscard]] virtual std::string_view toolchain_id() const noexcept {
        return "clang";
    }

    // Returns the BMI file extension used by this toolchain (".pcm", ".gcm", or ".ifc").
    [[nodiscard]] virtual std::string_view module_extension() const noexcept {
        return ".pcm";
    }

    // Returns the object file extension (".o" on POSIX, ".obj" on Windows MSVC ABI).
    [[nodiscard]] virtual std::string_view object_extension() const noexcept {
        return ".o";
    }

    // Returns the executable file extension ("" on POSIX, ".exe" on Windows).
    [[nodiscard]] virtual std::string_view exe_extension() const noexcept {
        return "";
    }

    // Returns the platform static library filename for `name` ("lib<name>.a" or "<name>.lib").
    [[nodiscard]] virtual std::string static_lib_filename(std::string_view name) const {
        return std::format("lib{}.a", name);
    }

    // Returns the platform shared library filename for `name`
    // ("lib<name>.so", "lib<name>.dylib", or "<name>.dll").
    [[nodiscard]] virtual std::string shared_lib_filename(std::string_view name) const {
#ifdef __APPLE__
        return std::format("lib{}.dylib", name);
#else
        return std::format("lib{}.so", name);
#endif
    }

    // Returns the Windows DLL import library filename ("<name>.lib") or empty on POSIX.
    [[nodiscard]] virtual std::string import_lib_filename(std::string_view /*name*/) const {
        return {};
    }

    // Returns the header dependency file format emitted by this toolchain.
    [[nodiscard]] virtual DepfileFormat depfile_format() const noexcept {
        return DepfileFormat::Makefile;
    }

    // Returns the runtime dynamic-library search path environment variable name
    // ("LD_LIBRARY_PATH", "DYLD_LIBRARY_PATH", or "PATH").
    [[nodiscard]] virtual std::string_view runtime_lib_env_var() const noexcept {
#ifdef __APPLE__
        return "DYLD_LIBRARY_PATH";
#else
        return "LD_LIBRARY_PATH";
#endif
    }

    // Returns true for MSVC-CLI frontends (`msvc`, `clang-cl`), false for GNU drivers (`clang`, `gcc`).
    [[nodiscard]] virtual bool uses_msvc_flags() const noexcept {
        return false;
    }

    // Returns isolated environment variable overrides (e.g. VS INCLUDE/LIB/PATH)
    // required when invoking compiler/linker/scanner subprocesses outside a Dev Shell.
    [[nodiscard]] virtual const std::map<std::string, std::string>&
    env_overrides() const noexcept {
        static const std::map<std::string, std::string> kEmpty;
        return kEmpty;
    }

    // Returns the C++ compiler executable name/path (e.g. "clang++-21", "g++-15", "cl.exe").
    [[nodiscard]] virtual std::string cxx_compiler() const {
        return "clang++";
    }

    // Returns the paired C compiler executable name/path (e.g. "clang-21", "gcc-15", "cl.exe").
    [[nodiscard]] virtual std::string c_compiler() const {
        return "clang";
    }

    // Returns the C++ standard library ABI name ("libc++", "libstdc++", or "msvc-stl").
    [[nodiscard]] virtual std::string_view stdlib_name() const noexcept {
        return "libc++";
    }

    // Resolves host-dependent `-march=native`, `-mcpu=native`, and `-mtune=native`
    // flags in `opts.flags` into deterministic canonical flags safe across hybrid
    // CPU clusters.
    [[nodiscard]] virtual std::expected<CompileOptions, std::string>
    canonicalize_compile_options(const CompileOptions& opts,
                                 argo::process::ProcessRunner& runner) const;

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

    [[nodiscard]] std::string_view toolchain_id() const noexcept override {
        return "clang";
    }

    [[nodiscard]] std::string_view module_extension() const noexcept override {
        return ".pcm";
    }

    [[nodiscard]] std::string_view object_extension() const noexcept override {
        return config_.msvc_abi ? ".obj" : ".o";
    }

    [[nodiscard]] std::string_view exe_extension() const noexcept override {
        return config_.msvc_abi ? ".exe" : "";
    }

    [[nodiscard]] std::string static_lib_filename(std::string_view name) const override {
        return config_.msvc_abi ? std::format("{}.lib", name) : std::format("lib{}.a", name);
    }

    [[nodiscard]] std::string shared_lib_filename(std::string_view name) const override {
        if (config_.msvc_abi) {
            return std::format("{}.dll", name);
        }
#ifdef __APPLE__
        return std::format("lib{}.dylib", name);
#else
        return std::format("lib{}.so", name);
#endif
    }

    [[nodiscard]] std::string import_lib_filename(std::string_view name) const override {
        return config_.msvc_abi ? std::format("{}.lib", name) : std::string{};
    }

    [[nodiscard]] DepfileFormat depfile_format() const noexcept override {
        return DepfileFormat::Makefile;
    }

    [[nodiscard]] std::string_view runtime_lib_env_var() const noexcept override {
        if (config_.msvc_abi) {
            return "PATH";
        }
#ifdef __APPLE__
        return "DYLD_LIBRARY_PATH";
#else
        return "LD_LIBRARY_PATH";
#endif
    }

    [[nodiscard]] bool uses_msvc_flags() const noexcept override {
        return false;
    }

    [[nodiscard]] const std::map<std::string, std::string>& env_overrides() const noexcept override {
        return config_.env_overrides;
    }

    [[nodiscard]] std::string cxx_compiler() const override {
        return config_.compiler;
    }

    [[nodiscard]] std::string c_compiler() const override {
        return effective_c_compiler();
    }

    [[nodiscard]] std::string_view stdlib_name() const noexcept override {
        return config_.msvc_abi ? "msvc-stl" : "libc++";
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

std::string cxx_std_flag(const CompileOptions& opts) {
    return "-std=" + (opts.cxx_standard.empty() ? std::string("c++23") : opts.cxx_standard);
}

namespace detail {

EffectiveCrt resolve_effective_crt(const CompileOptions& opts) noexcept {
    const bool is_static = (opts.crt == "static");
    const bool is_debug_profile = (opts.profile == BuildProfile::Debug);
    if (is_static) {
        return is_debug_profile ? EffectiveCrt::StaticDebug : EffectiveCrt::StaticRelease;
    }
    return is_debug_profile ? EffectiveCrt::DynamicDebug : EffectiveCrt::DynamicRelease;
}

std::string_view msvc_crt_flag(const CompileOptions& opts) noexcept {
    switch (resolve_effective_crt(opts)) {
    case EffectiveCrt::DynamicDebug:
        return "/MDd";
    case EffectiveCrt::DynamicRelease:
        return "/MD";
    case EffectiveCrt::StaticDebug:
        return "/MTd";
    case EffectiveCrt::StaticRelease:
        return "/MT";
    }
    return "/MDd";
}

std::string_view clang_ms_runtime_flag(const CompileOptions& opts) noexcept {
    switch (resolve_effective_crt(opts)) {
    case EffectiveCrt::DynamicDebug:
        return "-fms-runtime-lib=dll_dbg";
    case EffectiveCrt::DynamicRelease:
        return "-fms-runtime-lib=dll";
    case EffectiveCrt::StaticDebug:
        return "-fms-runtime-lib=static_dbg";
    case EffectiveCrt::StaticRelease:
        return "-fms-runtime-lib=static";
    }
    return "-fms-runtime-lib=dll_dbg";
}

std::string_view crt_fingerprint_token(const CompileOptions& opts) noexcept {
    switch (resolve_effective_crt(opts)) {
    case EffectiveCrt::DynamicDebug:
        return "MDd";
    case EffectiveCrt::DynamicRelease:
        return "MD";
    case EffectiveCrt::StaticDebug:
        return "MTd";
    case EffectiveCrt::StaticRelease:
        return "MT";
    }
    return "MDd";
}

bool is_msvc_crt_switch(std::string_view flag) noexcept {
    return flag == "/MD" || flag == "/MDd" || flag == "/MT" || flag == "/MTd" || flag == "-MD" ||
           flag == "-MDd" || flag == "-MT" || flag == "-MTd";
}

bool has_explicit_msvc_crt_flag(std::span<const std::string> flags) noexcept {
    for (const auto& f : flags) {
        if (is_msvc_crt_switch(f)) {
            return true;
        }
    }
    return false;
}

std::string_view effective_msvc_crt_token(const CompileOptions& opts) noexcept {
    std::string_view tok = crt_fingerprint_token(opts);
    for (const auto& f : opts.flags) {
        if (is_msvc_crt_switch(f)) {
            tok = std::string_view(f).substr(1);
        }
    }
    return tok;
}

bool is_msvc_unconditional_std_flag(std::string_view flag) noexcept {
    if (flag.size() < 2 || (flag[0] != '/' && flag[0] != '-')) {
        return false;
    }
    const std::string_view body = flag.substr(1);
    return body == "permissive-" || body == "EHsc" || body == "nologo" || body == "utf-8";
}

bool has_explicit_clang_ms_runtime_flag(std::span<const std::string> flags) noexcept {
    for (const auto& f : flags) {
        if (f.starts_with("-fms-runtime-lib=")) {
            return true;
        }
    }
    return false;
}

std::string_view effective_clang_ms_runtime_flag(const CompileOptions& opts) noexcept {
    std::string_view eff = clang_ms_runtime_flag(opts);
    for (const auto& f : opts.flags) {
        if (f.starts_with("-fms-runtime-lib=")) {
            eff = f;
        }
    }
    return eff;
}

void remove_dir_if_empty(const std::filesystem::path& dir) noexcept {
    std::error_code ec;
    if (!dir.empty() && std::filesystem::is_directory(dir, ec) && !ec &&
        std::filesystem::is_empty(dir, ec) && !ec) {
        std::filesystem::remove(dir, ec);
    }
}

std::filesystem::path resolve_thinlto_cache_dir(const CompileOptions& opts,
                                                const std::filesystem::path& output_bin) {
    std::filesystem::path dir = opts.lto_cache_dir;
    bool should_create = false;
    if (!dir.empty()) {
        std::error_code ec;
        should_create = dir.is_absolute() ||
                        (!dir.parent_path().empty() && std::filesystem::exists(dir.parent_path(), ec) &&
                         !ec);
    } else {
        const auto parent = output_bin.parent_path();
        dir = parent.empty() ? (std::filesystem::path("deps") / "lto-cache")
                             : (parent / "deps" / "lto-cache");
        std::error_code ec;
        should_create = !parent.empty() && std::filesystem::exists(parent, ec) && !ec;
    }
    if (should_create) {
        (void)argo::fs::create_directories(dir);
    }
    return dir;
}

void maybe_auto_prune_global_std_cache(const std::filesystem::path& out_dir) noexcept {
    try {
        const auto cache_root = resolve_std_cache_root();
        if (cache_root.empty() || out_dir.empty()) {
            return;
        }
        std::error_code ec;
        if (std::filesystem::equivalent(out_dir.parent_path(), cache_root, ec) && !ec) {
            (void)prune_std_cache(cache_root, resolve_std_cache_max_bytes(), out_dir);
        }
    } catch (...) {
        // Best-effort non-fatal pruning.
    }
}

bool is_msvc_bmi_compat_define(std::string_view def) noexcept {
    static constexpr auto kDefinePrefixes = std::to_array<std::string_view>({
        "_ITERATOR_DEBUG_LEVEL",
        "_SECURE_SCL",
        "_HAS_EXCEPTIONS",
        "_CRT_SECURE_NO_WARNINGS",
        "_ALLOW_COMPILER_AND_STL_VERSION_MISMATCH",
        "_DISABLE_STL_ANNOTATION",
        "_DISABLE_STRING_ANNOTATION",
        "_DISABLE_VECTOR_ANNOTATION",
    });
    for (const auto prefix : kDefinePrefixes) {
        if (def == prefix || (def.starts_with(prefix) && def[prefix.size()] == '=')) {
            return true;
        }
    }
    return false;
}

bool is_msvc_bmi_compat_flag(std::string_view flag) noexcept {
    if (flag.size() < 2 || (flag[0] != '/' && flag[0] != '-')) {
        return false;
    }
    const std::string_view body = flag.substr(1);
    static constexpr auto kExact = std::to_array<std::string_view>({
        "GR-",
        "GR",
        "J",
        "GL",
        "MD",
        "MDd",
        "MT",
        "MTd",
        "fsanitize=address",
        "permissive",
        "permissive-",
    });
    for (const auto exact : kExact) {
        if (body == exact) {
            return true;
        }
    }
    static constexpr auto kPrefixes = std::to_array<std::string_view>({
        "fp:",
        "arch:",
        "EH",
        "Zc:",
        "D_ITERATOR_DEBUG_LEVEL",
        "D_SECURE_SCL",
        "D_HAS_EXCEPTIONS",
        "D_CRT_SECURE_NO_WARNINGS",
        "D_ALLOW_COMPILER_AND_STL_VERSION_MISMATCH",
        "D_DISABLE_STL_ANNOTATION",
        "D_DISABLE_STRING_ANNOTATION",
        "D_DISABLE_VECTOR_ANNOTATION",
    });
    for (const auto prefix : kPrefixes) {
        if (body.starts_with(prefix)) {
            return true;
        }
    }
    return is_pcm_compat_flag(flag);
}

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
        "-mpopcnt",
        "-msha",
        "-maes",
        "-mpclmul",
        "-mf16c",
        "-mssse3",
        "-mwbnoinvd",
        "-madx",
        "-mclflushopt",
        "-mclwb",
        "-mgfni",
        "-mlzcnt",
        "-mmovbe",
        "-mprfchw",
        "-mrdpid",
        "-mrdrnd",
        "-mrdseed",
        "-mserialize",
        "-mshstk",
        "-mvaes",
        "-mvpclmulqdq",
        "-mwaitpkg",
        "-mxsave",
        "-mxsavec",
        "-mxsaveopt",
        "-mxsaves",
        "-muintr",
        "-mhreset",
        "-mcmpccxadd",
        "-mpku",
        "-mptwrite",
        "-mfsgsbase",
        "-mfxsr",
        "-msahf",
        "-mcx16",
        "-mmmx",
        "-mpconfig",
        "-mmovdiri",
        "-mmovdir64b",
        "-m32",
        "-m64",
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
        "-mno-",
        "-mavx",
        "-msse",
        "-mbmi",
        "-mamx-",
        // Sanitizer, Windows CRT & stdlib hardening flags
        "-fsanitize=",
        "-ftrivial-auto-var-init=",
        "-fms-runtime-lib=",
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

std::size_t estimate_command_line_length(std::span<const std::string> args) noexcept {
    std::size_t total = 0;
    for (const auto& arg : args) {
        // Account for potential surrounding quotes + trailing space separator.
        total += arg.size() + 3;
    }
    return total;
}

namespace {

[[nodiscard]] std::string gnu_rsp_quote_arg(std::string_view arg) {
    if (arg.empty()) {
        return R"("")";
    }
    const bool needs_quotes =
        arg.find_first_of(" \t\r\n\v\"'\\") != std::string_view::npos;
    if (!needs_quotes) {
        return std::string(arg);
    }
    std::string out;
    out.reserve(arg.size() + 4);
    out.push_back('"');
    for (const char ch : arg) {
        if (ch == '\\' || ch == '"') {
            out.push_back('\\');
        }
        out.push_back(ch);
    }
    out.push_back('"');
    return out;
}

} // namespace

std::string format_response_file(std::span<const std::string> args, ResponseFileSyntax syntax) {
    std::string out;
    out.reserve(estimate_command_line_length(args));
    for (std::size_t i = 0; i < args.size(); ++i) {
        if (i > 0) {
            out.push_back(' ');
        }
        if (syntax == ResponseFileSyntax::Windows) {
            out += argo::process::win32_quote_arg(args[i]);
        } else {
            out += gnu_rsp_quote_arg(args[i]);
        }
    }
    return out;
}

std::expected<std::pair<std::vector<std::string>, ScopedResponseFile>, std::string>
maybe_spill_to_response_file(std::vector<std::string> args, ResponseFileSyntax syntax,
                             std::size_t threshold, std::size_t preserve_prefix,
                             const std::filesystem::path& rsp_dir_hint) {
    if (args.size() <= preserve_prefix || estimate_command_line_length(args) <= threshold) {
        return std::pair<std::vector<std::string>, ScopedResponseFile>{std::move(args),
                                                                       ScopedResponseFile{}};
    }

    std::filesystem::path dir = rsp_dir_hint;
    if (dir.empty()) {
        std::error_code ec;
        dir = std::filesystem::temp_directory_path(ec);
        if (ec || dir.empty()) {
            return std::unexpected(
                std::format("failed to resolve temp directory for @rsp file: {}", ec.message()));
        }
    } else if (auto mk = argo::fs::create_directories(dir); !mk) {
        return std::unexpected(mk.error());
    }

    const auto rsp_base = dir / "argo-cmd.rsp";
    auto rsp_path = make_unique_tmp_path(rsp_base);
    rsp_path += ".rsp";

    const std::span<const std::string> tail(args.data() + preserve_prefix,
                                            args.size() - preserve_prefix);
    const std::string content = format_response_file(tail, syntax);
    if (auto w = argo::fs::write_text_file(rsp_path, content); !w) {
        return std::unexpected(
            std::format("failed to write response file '{}': {}", rsp_path.string(), w.error()));
    }

    std::vector<std::string> spilled;
    spilled.reserve(preserve_prefix + 1);
    for (std::size_t i = 0; i < preserve_prefix; ++i) {
        spilled.push_back(std::move(args[i]));
    }
    spilled.push_back("@" + rsp_path.string());
    return std::pair<std::vector<std::string>, ScopedResponseFile>{
        std::move(spilled), ScopedResponseFile(std::move(rsp_path))};
}

std::expected<void, std::string>
run_checked(argo::process::ProcessRunner& runner, std::vector<std::string> args,
            std::string_view step_name, const std::map<std::string, std::string>& env_overrides,
            bool allow_rsp_spill, ResponseFileSyntax rsp_syntax, std::size_t preserve_prefix) {
    static std::mutex diag_mtx;
    const std::vector<std::string> display_args = args;

    ScopedResponseFile rsp_guard;
    if (allow_rsp_spill && args.size() > preserve_prefix &&
        estimate_command_line_length(args) > kDefaultRspThreshold) {
        auto spilled = maybe_spill_to_response_file(std::move(args), rsp_syntax,
                                                    kDefaultRspThreshold, preserve_prefix);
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
    if (!res->output.empty()) {
        std::scoped_lock lock(diag_mtx);
        std::print(std::cerr, "{}", res->output);
    }
    if (res->exit_code != 0) {
        const std::string cmd = argo::process::join_shell_command(display_args);
        return std::unexpected(std::format("{} failed with exit code {}\n  command: {}", step_name,
                                           res->exit_code, cmd));
    }
    return {};
}

std::expected<void, std::string> run_checked(argo::process::ProcessRunner& runner,
                                             std::vector<std::string> args,
                                             std::string_view step_name) {
    static const std::map<std::string, std::string> kNoEnv;
    return run_checked(runner, std::move(args), step_name, kNoEnv, /*allow_rsp_spill=*/false);
}

void prepend_wrapper(std::vector<std::string>& args, const CompileOptions& opts) {
    if (!opts.wrapper.empty()) {
        args.insert(args.begin(), opts.wrapper);
    }
}

namespace {

[[nodiscard]] bool ends_with_ci(std::string_view sv, std::string_view suffix) noexcept {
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

[[nodiscard]] bool has_path_sep(std::string_view sv) noexcept {
    return sv.find('/') != std::string_view::npos || sv.find('\\') != std::string_view::npos;
}

} // namespace

void append_link_dirs_and_libs(std::vector<std::string>& args, const CompileOptions& opts,
                               bool msvc_abi) {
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
        if (msvc_abi) {
            if (lib.starts_with("-l") || lib.starts_with("-Wl,") || lib.starts_with("-") ||
                lib.starts_with("/")) {
                args.push_back(lib);
            } else {
                std::string_view spec = lib;
                if (spec.starts_with("static=")) {
                    spec.remove_prefix(7);
                } else if (spec.starts_with("dylib=")) {
                    spec.remove_prefix(6);
                }
                if (spec.starts_with(':')) {
                    spec.remove_prefix(1);
                }
                if (spec.empty()) {
                    continue;
                }
                if (has_path_sep(spec) || ends_with_ci(spec, ".lib") ||
                    ends_with_ci(spec, ".dll")) {
                    args.push_back(std::string(spec));
                } else {
                    args.push_back("-l" + std::string(spec));
                }
            }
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
            } else if (has_path_sep(rest)) {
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
            } else if (has_path_sep(spec)) {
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

void append_msvc_link_dirs_and_libs(std::vector<std::string>& args, const CompileOptions& opts) {
    for (const auto& dir : opts.link_dirs) {
        if (dir.empty()) {
            continue;
        }
        if (dir.starts_with("/LIBPATH:") || dir.starts_with("-LIBPATH:") ||
            dir.starts_with("/libpath:") || dir.starts_with("-libpath:")) {
            args.push_back(dir);
        } else if (dir.starts_with("-L")) {
            args.push_back("/LIBPATH:" + dir.substr(2));
        } else {
            args.push_back("/LIBPATH:" + dir);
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
        if (lib.starts_with("/")) {
            args.push_back(lib);
            continue;
        }
        if (lib.starts_with("-l")) {
            std::string_view rest = std::string_view(lib).substr(2);
            if (rest.starts_with(':')) {
                rest.remove_prefix(1);
            }
            if (rest.empty()) {
                continue;
            }
            if (ends_with_ci(rest, ".lib") || has_path_sep(rest)) {
                args.push_back(std::string(rest));
            } else {
                args.push_back(std::string(rest) + ".lib");
            }
            continue;
        }
        if (lib.starts_with("-")) {
            args.push_back(lib);
            continue;
        }
        std::string_view spec = lib;
        if (spec.starts_with("static=")) {
            spec.remove_prefix(7);
        } else if (spec.starts_with("dylib=")) {
            spec.remove_prefix(6);
        }
        if (spec.starts_with(':')) {
            spec.remove_prefix(1);
        }
        if (spec.empty()) {
            continue;
        }
        if (has_path_sep(spec) || ends_with_ci(spec, ".lib") || ends_with_ci(spec, ".obj")) {
            args.push_back(std::string(spec));
        } else {
            args.push_back(std::string(spec) + ".lib");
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
    return flag.starts_with("-std=c++") || flag.starts_with("-std=gnu++") ||
           flag.starts_with("-stdlib=") || flag.starts_with("-fmodules") ||
           flag.starts_with("-fmodule-") || flag == "-fno-exceptions" || flag == "-fno-rtti" ||
           flag == "-Weffc++" || flag == "-Wold-style-cast" || flag == "-Woverloaded-virtual" ||
           flag == "-Wnon-virtual-dtor";
}

bool is_msvc_cpp_only_flag(std::string_view flag) noexcept {
    if (is_cpp_only_flag(flag)) {
        return true;
    }
    if (flag.size() < 2 || (flag[0] != '/' && flag[0] != '-')) {
        return false;
    }
    const std::string_view body = flag.substr(1);
    return body.starts_with("std:c++") || body.starts_with("EH") || body == "GR-" || body == "GR" ||
           body == "permissive-" || body == "permissive" || body == "TP" || body == "interface" ||
           body == "internalPartition" || body.starts_with("ifc") ||
           body.starts_with("reference") || body == "Zc:__cplusplus";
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
        std::string base_tok;
        if (meta && digest) {
            base_tok = std::format("file:{}:{}:{:016x}", meta->size, meta->mtime_ns, *digest);
        } else if (meta) {
            base_tok = std::format("file:{}:{}", meta->size, meta->mtime_ns);
        } else {
            return "file:unreadable";
        }
        // For MSVC `.pgd` databases, also hash any sibling `*.pgc` count files so
        // collecting or updating `.pgc` runs automatically invalidates the token.
        if (ends_with_ci(pgo_path.extension().string(), ".pgd")) {
            const auto parent = pgo_path.parent_path();
            if (!parent.empty()) {
                std::vector<std::filesystem::path> pgcs;
                std::error_code dir_ec;
                for (const auto& entry : std::filesystem::directory_iterator(parent, dir_ec)) {
                    if (dir_ec) {
                        break;
                    }
                    std::error_code fe;
                    if (entry.is_regular_file(fe) && !fe &&
                        ends_with_ci(entry.path().extension().string(), ".pgc")) {
                        pgcs.push_back(entry.path());
                    }
                }
                if (!pgcs.empty()) {
                    std::ranges::sort(pgcs);
                    std::string pgc_payload;
                    for (const auto& pgc : pgcs) {
                        const auto pmeta = argo::fs::file_meta(pgc);
                        const auto pdig = hash_file_contents_fnv1a_64(pgc);
                        pgc_payload += pgc.filename().string();
                        if (pmeta) {
                            pgc_payload += std::format(":{}:{}", pmeta->size, pmeta->mtime_ns);
                        }
                        if (pdig) {
                            pgc_payload += std::format(":{:016x}", *pdig);
                        }
                        pgc_payload.push_back('\x1f');
                    }
                    base_tok += std::format("|pgc:{}:{:016x}", pgcs.size(), fnv1a_64(pgc_payload));
                }
            }
        }
        return base_tok;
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

namespace {

[[nodiscard]] std::string_view trim_ascii(std::string_view sv) noexcept {
    while (!sv.empty() &&
           (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r' || sv.front() == '\n')) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() &&
           (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r' || sv.back() == '\n')) {
        sv.remove_suffix(1);
    }
    return sv;
}

[[nodiscard]] std::string normalize_whitespace(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    bool in_space = true;
    for (const char c : sv) {
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            if (!in_space) {
                out.push_back(' ');
                in_space = true;
            }
        } else {
            out.push_back(c);
            in_space = false;
        }
    }
    if (!out.empty() && out.back() == ' ') {
        out.pop_back();
    }
    return out;
}

[[nodiscard]] std::string normalize_feature_key(std::string_view feat) {
    std::string out;
    out.reserve(feat.size());
    for (const char c : feat) {
        if (c == '_' || c == '-' || c == '.') {
            continue;
        }
        if (c >= 'A' && c <= 'Z') {
            out.push_back(static_cast<char>(c - 'A' + 'a'));
        } else {
            out.push_back(c);
        }
    }
    return out;
}

struct CpuInfoBlock {
    int cpu_id = -1;
    std::string flags;
    std::string signature;
};

[[nodiscard]] std::vector<CpuInfoBlock> parse_cpuinfo_blocks(std::string_view cpuinfo_text) {
    std::vector<CpuInfoBlock> blocks;
    std::optional<int> cur_cpu;
    std::string cur_flags;
    std::string cur_part;

    auto flush = [&]() {
        if (cur_cpu.has_value()) {
            std::string norm_flags = normalize_whitespace(cur_flags);
            std::string sig = norm_flags;
            sig.push_back('\x1f');
            sig += cur_part;
            blocks.push_back(CpuInfoBlock{*cur_cpu, std::move(norm_flags), std::move(sig)});
        }
        cur_cpu = std::nullopt;
        cur_flags.clear();
        cur_part.clear();
    };

    std::size_t pos = 0;
    while (pos <= cpuinfo_text.size()) {
        const std::size_t nl = cpuinfo_text.find('\n', pos);
        const std::string_view raw_line =
            (nl == std::string_view::npos) ? cpuinfo_text.substr(pos)
                                           : cpuinfo_text.substr(pos, nl - pos);
        const std::string_view line = trim_ascii(raw_line);
        if (line.empty()) {
            flush();
        } else if (const std::size_t colon = line.find(':'); colon != std::string_view::npos) {
            const std::string_view key = trim_ascii(line.substr(0, colon));
            const std::string_view val = trim_ascii(line.substr(colon + 1));
            if (key == "processor") {
                if (cur_cpu.has_value()) {
                    flush();
                }
                int parsed_cpu = -1;
                const char* const begin = val.data();
                const char* const end = val.data() + val.size();
                const auto [ptr, ec] = std::from_chars(begin, end, parsed_cpu);
                if (ec == std::errc{} && ptr == end && parsed_cpu >= 0) {
                    cur_cpu = parsed_cpu;
                }
            } else if (key == "flags" || key == "Features") {
                cur_flags = std::string(val);
            } else if (key == "CPU part") {
                cur_part = std::string(val);
            }
        }
        if (nl == std::string_view::npos) {
            break;
        }
        pos = nl + 1;
    }
    flush();
    return blocks;
}

[[nodiscard]] std::vector<std::string> tokenize_probe_line(std::string_view line) {
    std::vector<std::string> tokens;
    std::size_t i = 0;
    const std::size_t n = line.size();
    while (i < n) {
        while (i < n && (line[i] == ' ' || line[i] == '\t' || line[i] == '\r')) {
            ++i;
        }
        if (i >= n) {
            break;
        }
        std::string tok;
        while (i < n && line[i] != ' ' && line[i] != '\t' && line[i] != '\r') {
            if (line[i] == '"' || line[i] == '\'') {
                const char q = line[i++];
                while (i < n && line[i] != q) {
                    if (q == '"' && line[i] == '\\' && i + 1 < n) {
                        ++i;
                    }
                    tok.push_back(line[i++]);
                }
                if (i < n && line[i] == q) {
                    ++i;
                }
            } else if (line[i] == '\\' && i + 1 < n) {
                ++i;
                tok.push_back(line[i++]);
            } else {
                tok.push_back(line[i++]);
            }
        }
        if (!tok.empty()) {
            tokens.push_back(std::move(tok));
        }
    }
    return tokens;
}

[[nodiscard]] bool is_clang_unsupported_mno_feature(std::string_view feat) noexcept {
    static constexpr auto kUnsupported = std::to_array<std::string_view>({
        "64bit",
        "cmov",
        "cx8",
        "egpr",
        "ccmp",
        "cf",
        "zu",
        "ndd",
        "push2pop2",
        "nf",
        "ppx",
        "avx10.1-256",
        "avx10.1-512",
        "avx10.2-256",
        "avx10.2-512",
    });
    for (const auto item : kUnsupported) {
        if (feat == item) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] bool is_gcc_non_feature_m_option(std::string_view suffix) noexcept {
    static constexpr auto kNonFeatures = std::to_array<std::string_view>({
        "32",
        "64",
        "x32",
        "16",
        "thumb",
        "arm",
        "red-zone",
        "accumulate-outgoing-args",
        "align-stringops",
        "fancy-math-387",
        "fp-ret-in-387",
        "hard-float",
        "soft-float",
        "ieee-fp",
        "push-args",
        "tls-direct-seg-refs",
        "80387",
        "128bit-long-double",
        "96bit-long-double",
        "glibc",
        "uClibc",
        "musl",
        "bionic",
    });
    for (const auto item : kNonFeatures) {
        if (suffix == item) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] std::vector<std::string> compute_canonical_native_flags_common(
    std::span<const NativeProbeResult> probes, std::string_view raw_flag,
    std::span<const std::string> extra_divergent_cpuinfo_flags, bool is_clang) {
    if (probes.empty()) {
        return {};
    }

    // Fold each probe's feature list so repeated toggles follow last-wins semantics.
    std::vector<std::map<std::string, bool, std::less<>>> folded(probes.size());
    std::vector<std::size_t> enabled_counts(probes.size(), 0);
    for (std::size_t p = 0; p < probes.size(); ++p) {
        auto& fmap = folded[p];
        for (const auto& [feat, enabled] : probes[p].features) {
            if (!feat.empty()) {
                fmap.insert_or_assign(feat, enabled);
            }
        }
        std::size_t cnt = 0;
        for (const auto& entry : fmap) {
            if (entry.second) {
                ++cnt;
            }
        }
        enabled_counts[p] = cnt;
    }

    auto pick_cpu = [&](bool prefer_tune) -> std::string {
        std::string best_cpu;
        std::size_t best_count = std::numeric_limits<std::size_t>::max();
        for (std::size_t p = 0; p < probes.size(); ++p) {
            const std::string& cand =
                prefer_tune ? (!probes[p].tune_cpu.empty() ? probes[p].tune_cpu
                                                           : probes[p].target_cpu)
                            : probes[p].target_cpu;
            if (cand.empty()) {
                continue;
            }
            if (best_cpu.empty() || enabled_counts[p] < best_count ||
                (enabled_counts[p] == best_count && cand < best_cpu)) {
                best_cpu = cand;
                best_count = enabled_counts[p];
            }
        }
        return best_cpu;
    };

    if (raw_flag == "-mtune=native") {
        const std::string tune_cpu = pick_cpu(/*prefer_tune=*/true);
        if (tune_cpu.empty()) {
            return {};
        }
        return {"-mtune=" + tune_cpu};
    }

    const std::string canonical_cpu = pick_cpu(/*prefer_tune=*/false);
    if (canonical_cpu.empty()) {
        return {};
    }

    const std::string prefix = raw_flag.starts_with("-mcpu=") ? "-mcpu=" : "-march=";
    std::vector<std::string> out;
    out.push_back(prefix + canonical_cpu);

    struct FeaturePolarity {
        bool saw_plus = false;
        bool saw_minus = false;
    };
    std::map<std::string, FeaturePolarity, std::less<>> polarity;
    for (const auto& fmap : folded) {
        for (const auto& [feat, enabled] : fmap) {
            auto& pol = polarity[feat];
            if (enabled) {
                pol.saw_plus = true;
            } else {
                pol.saw_minus = true;
            }
        }
    }

    std::set<std::string, std::less<>> norm_cpuinfo_divergent;
    for (const auto& df : extra_divergent_cpuinfo_flags) {
        auto key = normalize_feature_key(df);
        if (!key.empty()) {
            norm_cpuinfo_divergent.insert(std::move(key));
        }
    }

    // Emit disables in deterministic lexicographical order (std::map iteration order).
    for (const auto& [feat, pol] : polarity) {
        const bool diverged_in_probes = pol.saw_plus && pol.saw_minus;
        const bool diverged_in_cpuinfo =
            !norm_cpuinfo_divergent.empty() &&
            norm_cpuinfo_divergent.contains(normalize_feature_key(feat));
        if (!diverged_in_probes && !diverged_in_cpuinfo) {
            continue;
        }
        if (is_clang && is_clang_unsupported_mno_feature(feat)) {
            out.emplace_back("-Xclang");
            out.emplace_back("-target-feature");
            out.emplace_back("-Xclang");
            out.push_back("-" + feat);
        } else {
            out.push_back("-mno-" + feat);
        }
    }
    return out;
}

struct NativeArchCacheState {
    std::mutex mtx;
    std::map<std::string, std::vector<std::string>, std::less<>> entries;
};

[[nodiscard]] NativeArchCacheState& native_arch_cache() {
    static NativeArchCacheState state;
    return state;
}

[[nodiscard]] std::optional<NativeProbeResult>
run_single_native_probe(std::string_view compiler, bool is_gcc, std::string_view target_triple,
                        std::string_view raw_flag, std::optional<int> cpu_id,
                        argo::process::ProcessRunner& runner,
                        const std::map<std::string, std::string>& env_overrides) {
    argo::process::CommandSpec spec;
    spec.args.emplace_back(compiler);
    spec.args.emplace_back("-###");
    if (!is_gcc && !target_triple.empty()) {
        spec.args.push_back(std::format("--target={}", target_triple));
    }
    spec.args.emplace_back("-x");
    spec.args.emplace_back("c++");
    spec.args.emplace_back("-c");
#ifdef _WIN32
    spec.args.emplace_back("NUL");
#else
    spec.args.emplace_back("/dev/null");
#endif
    spec.args.emplace_back(raw_flag);
    spec.capture_output = true;
    spec.env_overrides = env_overrides;
    if (cpu_id.has_value()) {
        spec.cpu_affinity = std::to_string(*cpu_id);
    }

    const auto res = runner.run(spec);
    if (!res || res->exit_code != 0) {
        return std::nullopt;
    }
    const std::string& text = !res->stderr_output.empty() ? res->stderr_output : res->output;
    if (text.empty()) {
        return std::nullopt;
    }
    return is_gcc ? parse_gcc_native_probe(text) : parse_clang_native_probe(text);
}

[[nodiscard]] std::vector<std::string>
resolve_native_flag_cached(std::string_view compiler, bool is_gcc, std::string_view target_triple,
                           std::string_view raw_flag, argo::process::ProcessRunner& runner,
                           bool& cpuinfo_loaded, std::vector<int>& rep_cpus,
                           std::vector<std::string>& divergent_cpuinfo_flags,
                           const std::map<std::string, std::string>& env_overrides) {
    const std::string cache_key =
        std::format("{}|{}|{}|{}", compiler, is_gcc ? "gcc" : "clang", target_triple, raw_flag);
    {
        auto& cache = native_arch_cache();
        std::scoped_lock lock(cache.mtx);
        if (const auto it = cache.entries.find(cache_key); it != cache.entries.end()) {
            return it->second;
        }
    }

    if (!cpuinfo_loaded) {
        cpuinfo_loaded = true;
#ifdef __linux__
        if (const auto cpuinfo = argo::fs::read_text_file("/proc/cpuinfo")) {
            rep_cpus = select_representative_cpus_from_cpuinfo(*cpuinfo);
            divergent_cpuinfo_flags = extract_divergent_cpuinfo_flags(*cpuinfo);
        }
#endif
    }

    std::vector<NativeProbeResult> probes;
    if (raw_flag == "-mtune=native") {
        // `-mtune=native` only resolves the tuning CPU name; a single probe suffices.
        if (!rep_cpus.empty()) {
            for (const int cpu : rep_cpus) {
                if (auto p = run_single_native_probe(compiler, is_gcc, target_triple, raw_flag, cpu,
                                                     runner, env_overrides)) {
                    probes.push_back(std::move(*p));
                    break;
                }
            }
        }
    } else if (!rep_cpus.empty()) {
        probes.reserve(rep_cpus.size());
        for (const int cpu : rep_cpus) {
            if (auto p = run_single_native_probe(compiler, is_gcc, target_triple, raw_flag, cpu,
                                                 runner, env_overrides)) {
                probes.push_back(std::move(*p));
            }
        }
    }

    // Fallback to an unpinned probe (non-Linux, missing /proc/cpuinfo, or process
    // affinity mask restricted to a CPU ID not in `rep_cpus`, e.g. `taskset -c 5`).
    if (probes.empty()) {
        if (auto p = run_single_native_probe(compiler, is_gcc, target_triple, raw_flag,
                                             std::nullopt, runner, env_overrides)) {
            probes.push_back(std::move(*p));
        }
    }

    auto resolved =
        is_gcc ? compute_canonical_gcc_native_flags(probes, raw_flag, divergent_cpuinfo_flags)
               : compute_canonical_clang_native_flags(probes, raw_flag, divergent_cpuinfo_flags);

    if (!resolved.empty()) {
        auto& cache = native_arch_cache();
        std::scoped_lock lock(cache.mtx);
        cache.entries.insert_or_assign(cache_key, resolved);
    }
    return resolved;
}

} // namespace

bool is_native_arch_flag(std::string_view flag) noexcept {
    return flag == "-march=native" || flag == "-mcpu=native" || flag == "-mtune=native";
}

void clear_native_arch_cache() {
    auto& cache = native_arch_cache();
    std::scoped_lock lock(cache.mtx);
    cache.entries.clear();
}

std::expected<CompileOptions, std::string> canonicalize_native_arch_options_impl(
    const CompileOptions& opts, std::string_view compiler, bool is_gcc,
    argo::process::ProcessRunner& runner,
    const std::map<std::string, std::string>& env_overrides) {
    // Zero-overhead fast path: skip all probing/locking when no native flag is present.
    const bool has_native = std::ranges::any_of(
        opts.flags, [](const std::string& fl) { return is_native_arch_flag(fl); });
    if (!has_native) {
        return opts;
    }

    bool cpuinfo_loaded = false;
    std::vector<int> rep_cpus;
    std::vector<std::string> divergent_cpuinfo_flags;

    CompileOptions out = opts;
    std::vector<std::string> new_flags;
    new_flags.reserve(opts.flags.size() + 4);
    for (const auto& flag : opts.flags) {
        if (!is_native_arch_flag(flag)) {
            new_flags.push_back(flag);
            continue;
        }
        auto replacement =
            resolve_native_flag_cached(compiler, is_gcc, opts.target_triple, flag, runner,
                                       cpuinfo_loaded, rep_cpus, divergent_cpuinfo_flags,
                                       env_overrides);
        if (replacement.empty()) {
            // Preserve the original flag if probing yielded no parseable output
            // (e.g. non-capturing or mocked runner).
            new_flags.push_back(flag);
        } else {
            for (auto& rf : replacement) {
                new_flags.push_back(std::move(rf));
            }
        }
    }
    out.flags = std::move(new_flags);
    return out;
}

} // namespace detail

std::vector<int> select_representative_cpus_from_cpuinfo(std::string_view cpuinfo_text) {
    const auto blocks = detail::parse_cpuinfo_blocks(cpuinfo_text);
    std::vector<int> representatives;
    std::set<std::string, std::less<>> seen_signatures;
    for (const auto& blk : blocks) {
        if (seen_signatures.insert(blk.signature).second) {
            representatives.push_back(blk.cpu_id);
        }
    }
    return representatives;
}

std::vector<std::string> extract_divergent_cpuinfo_flags(std::string_view cpuinfo_text) {
    const auto blocks = detail::parse_cpuinfo_blocks(cpuinfo_text);
    std::vector<std::set<std::string, std::less<>>> flag_sets;
    for (const auto& blk : blocks) {
        if (blk.flags.empty()) {
            continue;
        }
        std::set<std::string, std::less<>> cur;
        std::size_t pos = 0;
        while (pos < blk.flags.size()) {
            const std::size_t sp = blk.flags.find(' ', pos);
            const std::string_view tok = (sp == std::string_view::npos)
                                             ? std::string_view(blk.flags).substr(pos)
                                             : std::string_view(blk.flags).substr(pos, sp - pos);
            if (!tok.empty()) {
                cur.emplace(tok);
            }
            if (sp == std::string_view::npos) {
                break;
            }
            pos = sp + 1;
        }
        if (!cur.empty()) {
            flag_sets.push_back(std::move(cur));
        }
    }
    if (flag_sets.size() < 2) {
        return {};
    }

    std::set<std::string, std::less<>> all_union;
    std::set<std::string, std::less<>> all_inter = flag_sets.front();
    for (const auto& fs : flag_sets) {
        for (const auto& f : fs) {
            all_union.insert(f);
        }
        std::set<std::string, std::less<>> next_inter;
        for (const auto& f : all_inter) {
            if (fs.contains(f)) {
                next_inter.insert(f);
            }
        }
        all_inter = std::move(next_inter);
    }

    std::vector<std::string> divergent;
    for (const auto& f : all_union) {
        if (!all_inter.contains(f)) {
            divergent.push_back(f);
        }
    }
    return divergent;
}

std::optional<NativeProbeResult> parse_clang_native_probe(std::string_view stderr_text) {
    std::size_t pos = 0;
    while (pos <= stderr_text.size()) {
        const std::size_t nl = stderr_text.find('\n', pos);
        const std::string_view line =
            (nl == std::string_view::npos) ? stderr_text.substr(pos)
                                           : stderr_text.substr(pos, nl - pos);
        const auto tokens = detail::tokenize_probe_line(line);
        if (tokens.size() >= 2 && std::ranges::find(tokens, "-cc1") != tokens.end()) {
            NativeProbeResult res;
            for (std::size_t i = 0; i < tokens.size(); ++i) {
                if (tokens[i] == "-target-cpu" && i + 1 < tokens.size()) {
                    res.target_cpu = tokens[++i];
                } else if (tokens[i] == "-tune-cpu" && i + 1 < tokens.size()) {
                    res.tune_cpu = tokens[++i];
                } else if (tokens[i] == "-target-feature" && i + 1 < tokens.size()) {
                    const std::string& feat_tok = tokens[++i];
                    if (feat_tok.size() >= 2 && (feat_tok[0] == '+' || feat_tok[0] == '-')) {
                        res.features.emplace_back(feat_tok.substr(1), feat_tok[0] == '+');
                    }
                }
            }
            if (!res.target_cpu.empty() || !res.tune_cpu.empty()) {
                return res;
            }
        }
        if (nl == std::string_view::npos) {
            break;
        }
        pos = nl + 1;
    }
    return std::nullopt;
}

std::optional<NativeProbeResult> parse_gcc_native_probe(std::string_view stderr_text) {
    std::size_t pos = 0;
    while (pos <= stderr_text.size()) {
        const std::size_t nl = stderr_text.find('\n', pos);
        const std::string_view line =
            (nl == std::string_view::npos) ? stderr_text.substr(pos)
                                           : stderr_text.substr(pos, nl - pos);
        const auto tokens = detail::tokenize_probe_line(line);
        if (!tokens.empty()) {
            const std::string_view argv0(tokens[0]);
            const std::size_t slash = argv0.rfind('/');
            const std::string_view bin =
                (slash == std::string_view::npos) ? argv0 : argv0.substr(slash + 1);
            if (bin == "cc1plus" || bin == "cc1") {
                NativeProbeResult res;
                for (std::size_t i = 1; i < tokens.size(); ++i) {
                    const std::string_view tok(tokens[i]);
                    if (tok.starts_with("-march=")) {
                        res.target_cpu = std::string(tok.substr(7));
                    } else if (tok.starts_with("-mcpu=")) {
                        if (res.target_cpu.empty()) {
                            res.target_cpu = std::string(tok.substr(6));
                        }
                    } else if (tok.starts_with("-mtune=")) {
                        res.tune_cpu = std::string(tok.substr(7));
                    } else if (tok.starts_with("-mno-")) {
                        const std::string_view feat = tok.substr(5);
                        if (!feat.empty() && feat.find('=') == std::string_view::npos) {
                            res.features.emplace_back(std::string(feat), false);
                        }
                    } else if (tok.starts_with("-m") && tok.size() > 2 &&
                               tok.find('=') == std::string_view::npos) {
                        const std::string_view feat = tok.substr(2);
                        if (!detail::is_gcc_non_feature_m_option(feat)) {
                            res.features.emplace_back(std::string(feat), true);
                        }
                    }
                }
                if (!res.target_cpu.empty() || !res.tune_cpu.empty()) {
                    return res;
                }
            }
        }
        if (nl == std::string_view::npos) {
            break;
        }
        pos = nl + 1;
    }
    return std::nullopt;
}

std::vector<std::string> compute_canonical_clang_native_flags(
    std::span<const NativeProbeResult> probes, std::string_view raw_flag,
    std::span<const std::string> extra_divergent_cpuinfo_flags) {
    return detail::compute_canonical_native_flags_common(
        probes, raw_flag, extra_divergent_cpuinfo_flags, /*is_clang=*/true);
}

std::vector<std::string> compute_canonical_gcc_native_flags(
    std::span<const NativeProbeResult> probes, std::string_view raw_flag,
    std::span<const std::string> extra_divergent_cpuinfo_flags) {
    return detail::compute_canonical_native_flags_common(
        probes, raw_flag, extra_divergent_cpuinfo_flags, /*is_clang=*/false);
}

std::expected<CompileOptions, std::string>
Toolchain::canonicalize_compile_options(const CompileOptions& opts,
                                        argo::process::ProcessRunner& /*runner*/) const {
    return opts;
}

std::expected<CompileOptions, std::string>
canonicalize_native_arch_options(const CompileOptions& opts, const Toolchain& toolchain,
                                 argo::process::ProcessRunner& runner) {
    return toolchain.canonicalize_compile_options(opts, runner);
}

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

// Appends optional `--target=`, `-O<n>`, optional `-g`, `-fPIC` (non-MSVC ABI),
// optional `-fms-runtime-lib=...` (MSVC ABI), LTO, and PCM-compatibility / codegen
// flags. When `include_preprocessor_defines` is false (compiling an already-precompiled
// `.pcm` to `.o`/`.obj`), preprocessor `-D*` flags are omitted to avoid
// `-Wunused-command-line-argument`.
void append_codegen_flags(std::vector<std::string>& args, const CompileOptions& opts,
                          bool include_pgo, bool include_preprocessor_defines,
                          bool msvc_abi = false) {
    if (!opts.target_triple.empty()) {
        args.push_back("--target=" + opts.target_triple);
    }
    args.push_back(std::format("-O{}", opts.opt_level));
    if (opts.debug) {
        args.push_back("-g");
    }
    if (opts.pic && !msvc_abi) {
        args.push_back("-fPIC");
    }
    if (msvc_abi && !detail::has_explicit_clang_ms_runtime_flag(opts.flags)) {
        args.emplace_back(detail::clang_ms_runtime_flag(opts));
    }
    append_clang_lto_flag(args, opts);
    if (include_pgo) {
        append_clang_pgo_flags(args, opts);
    }
    for (std::size_t i = 0; i < opts.flags.size(); ++i) {
        if (i + 3 < opts.flags.size() && opts.flags[i] == "-Xclang" &&
            opts.flags[i + 1] == "-target-feature" && opts.flags[i + 2] == "-Xclang") {
            args.push_back(opts.flags[i]);
            args.push_back(opts.flags[i + 1]);
            args.push_back(opts.flags[i + 2]);
            args.push_back(opts.flags[i + 3]);
            i += 3;
            continue;
        }
        const auto& flag = opts.flags[i];
        const bool msvc_define_flag = msvc_abi && include_preprocessor_defines &&
                                      flag.starts_with("-D") &&
                                      detail::is_msvc_bmi_compat_define(flag.substr(2));
        const bool keep = msvc_define_flag ||
                          (include_preprocessor_defines ? detail::is_pcm_compat_flag(flag)
                                                        : detail::is_pcm_codegen_flag(flag));
        if (keep) {
            args.push_back(flag);
        }
    }
    if (msvc_abi && include_preprocessor_defines) {
        for (const auto& def : opts.defines) {
            if (detail::is_msvc_bmi_compat_define(def)) {
                args.push_back("-D" + def);
            }
        }
    }
}

// Appends full user compilation flags (`--target=`, `-O<n>`, `-g`, `-fPIC` on POSIX,
// `-fms-runtime-lib=` on Windows MSVC ABI, optional LTO/PGO, `-I`, `-isystem`, `-D`,
// and all custom `opts.flags`).
void append_user_compile_flags(std::vector<std::string>& args, const CompileOptions& opts,
                               bool include_codegen_opt, bool msvc_abi = false) {
    if (!opts.target_triple.empty()) {
        args.push_back("--target=" + opts.target_triple);
    }
    args.push_back(std::format("-O{}", opts.opt_level));
    if (opts.debug) {
        args.push_back("-g");
    }
    if (opts.pic && !msvc_abi) {
        args.push_back("-fPIC");
    }
    if (msvc_abi && !detail::has_explicit_clang_ms_runtime_flag(opts.flags)) {
        args.emplace_back(detail::clang_ms_runtime_flag(opts));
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

// Appends `-fmodule-file=<name>=<pcm>` for every module dependency with a non-empty PCM path.
void append_module_files(std::vector<std::string>& args,
                         std::span<const ModuleMapping> module_deps) {
    for (const auto& mod : module_deps) {
        if (mod.pcm.empty() || mod.name.empty()) {
            continue;
        }
        args.push_back(std::format("-fmodule-file={}={}", mod.name, mod.pcm.string()));
    }
}

[[nodiscard]] bool is_dir_usable_for_std_cache(const std::filesystem::path& dir,
                                               std::string_view std_fp) {
    // Fast read-only cache hit check (works for Clang std.pcm, GCC std.gcm, MSVC std.ifc
    // paired with either std.o or std.obj).
    const auto pcm = argo::fs::exists(dir / "std.pcm");
    const auto gcm = argo::fs::exists(dir / "std.gcm");
    const auto ifc = argo::fs::exists(dir / "std.ifc");
    const auto obj_o = argo::fs::exists(dir / "std.o");
    const auto obj_win = argo::fs::exists(dir / "std.obj");
    const auto fp = argo::fs::read_text_file(dir / ".fingerprint");
    const bool has_bmi = (pcm && *pcm) || (gcm && *gcm) || (ifc && *ifc);
    const bool has_obj = (obj_o && *obj_o) || (obj_win && *obj_win);
    if (has_bmi && has_obj && fp && *fp == std_fp) {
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

namespace {

[[nodiscard]] std::uintmax_t compute_dir_bytes(const std::filesystem::path& dir) noexcept {
    std::uintmax_t total = 0;
    std::error_code ec;
    if (!std::filesystem::exists(dir, ec) || ec) {
        return 0;
    }
    if (std::filesystem::is_regular_file(dir, ec) && !ec) {
        const auto sz = std::filesystem::file_size(dir, ec);
        return ec ? 0 : sz;
    }
    for (std::filesystem::recursive_directory_iterator it(dir, ec), end; it != end && !ec;
         it.increment(ec)) {
        std::error_code fe;
        if (it->is_regular_file(fe) && !fe) {
            const auto sz = it->file_size(fe);
            if (!fe) {
                total += sz;
            }
        }
    }
    return total;
}

[[nodiscard]] bool is_cache_disabled_value(std::string_view raw) noexcept {
    while (!raw.empty() &&
           (raw.front() == ' ' || raw.front() == '\t' || raw.front() == '\r' ||
            raw.front() == '\n')) {
        raw.remove_prefix(1);
    }
    while (!raw.empty() &&
           (raw.back() == ' ' || raw.back() == '\t' || raw.back() == '\r' || raw.back() == '\n')) {
        raw.remove_suffix(1);
    }
    std::string low;
    low.reserve(raw.size());
    for (const char c : raw) {
        low.push_back((c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c);
    }
    return low == "off" || low == "none" || low == "0";
}

} // namespace

std::filesystem::path resolve_std_cache_root() {
    std::filesystem::path base;
    if (const char* env_cache = std::getenv("ARGO_CACHE_DIR");
        env_cache != nullptr && env_cache[0] != '\0') {
        const std::string_view val(env_cache);
        if (is_cache_disabled_value(val)) {
            return {};
        }
        base = std::filesystem::path(val);
    }
#ifdef _WIN32
    else if (const char* local_app_data = std::getenv("LOCALAPPDATA");
             local_app_data != nullptr && local_app_data[0] != '\0') {
        base = std::filesystem::path(local_app_data) / "argo" / "cache";
    } else if (const char* userprofile = std::getenv("USERPROFILE");
               userprofile != nullptr && userprofile[0] != '\0') {
        base = std::filesystem::path(userprofile) / ".argo" / "cache";
    } else if (const char* xdg = std::getenv("XDG_CACHE_HOME"); xdg != nullptr && xdg[0] != '\0') {
        base = std::filesystem::path(xdg) / "argo";
    } else if (const char* home = std::getenv("HOME"); home != nullptr && home[0] != '\0') {
        base = std::filesystem::path(home) / ".cache" / "argo";
    }
#else
    else if (const char* xdg = std::getenv("XDG_CACHE_HOME"); xdg != nullptr && xdg[0] != '\0') {
        base = std::filesystem::path(xdg) / "argo";
    } else if (const char* home = std::getenv("HOME"); home != nullptr && home[0] != '\0') {
        base = std::filesystem::path(home) / ".cache" / "argo";
    }
#endif
    if (base.empty()) {
        return {};
    }
    return base / "std";
}

std::uintmax_t resolve_std_cache_max_bytes() {
    if (const char* env_mb = std::getenv("ARGO_STD_CACHE_MAX_MB");
        env_mb != nullptr && env_mb[0] != '\0') {
        std::string_view sv(env_mb);
        while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t')) {
            sv.remove_prefix(1);
        }
        while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t')) {
            sv.remove_suffix(1);
        }
        std::uint64_t mb = 0;
        const auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), mb);
        if (ec == std::errc{} && ptr == sv.data() + sv.size()) {
            if (mb == 0) {
                return 0;
            }
            constexpr std::uint64_t kBytesPerMiB = 1024ULL * 1024ULL;
            if (mb > std::numeric_limits<std::uintmax_t>::max() / kBytesPerMiB) {
                return std::numeric_limits<std::uintmax_t>::max();
            }
            return static_cast<std::uintmax_t>(mb) * kBytesPerMiB;
        }
    }
    return kDefaultStdCacheMaxBytes;
}

void touch_std_cache_entry(const std::filesystem::path& entry_dir) noexcept {
    if (entry_dir.empty()) {
        return;
    }
    std::error_code ec;
    const auto now = std::filesystem::file_time_type::clock::now();
    const auto fp_file = entry_dir / ".fingerprint";
    if (std::filesystem::is_regular_file(fp_file, ec) && !ec) {
        std::filesystem::last_write_time(fp_file, now, ec);
    }
    ec.clear();
    if (std::filesystem::is_directory(entry_dir, ec) && !ec) {
        std::filesystem::last_write_time(entry_dir, now, ec);
    }
}

StdCachePruneStats prune_std_cache(const std::filesystem::path& cache_root,
                                   std::uintmax_t max_bytes,
                                   const std::filesystem::path& keep_dir) {
    StdCachePruneStats stats;
    std::error_code ec;
    if (cache_root.empty() || max_bytes == 0 || !std::filesystem::is_directory(cache_root, ec) ||
        ec) {
        return stats;
    }

    struct EntryInfo {
        std::filesystem::path path;
        std::uintmax_t bytes = 0;
        std::filesystem::file_time_type last_used = std::filesystem::file_time_type::min();
        bool is_keep = false;
    };

    std::vector<EntryInfo> entries;
    std::uintmax_t total_bytes = 0;
    const auto norm_keep = keep_dir.empty() ? std::filesystem::path{} : keep_dir.lexically_normal();

    for (const auto& dirent : std::filesystem::directory_iterator(cache_root, ec)) {
        if (ec) {
            break;
        }
        std::error_code de;
        if (!dirent.is_directory(de) || de) {
            continue;
        }
        EntryInfo info;
        info.path = dirent.path();
        info.bytes = compute_dir_bytes(info.path);

        // Use `.fingerprint` mtime when present (updated on cache hits), else directory mtime.
        const auto fp_file = info.path / ".fingerprint";
        std::error_code t_ec;
        if (std::filesystem::is_regular_file(fp_file, t_ec) && !t_ec) {
            info.last_used = std::filesystem::last_write_time(fp_file, t_ec);
        } else {
            t_ec.clear();
            info.last_used = std::filesystem::last_write_time(info.path, t_ec);
        }
        if (t_ec) {
            info.last_used = std::filesystem::file_time_type::min();
        }

        if (!norm_keep.empty()) {
            std::error_code eq_ec;
            info.is_keep = (std::filesystem::equivalent(info.path, norm_keep, eq_ec) && !eq_ec) ||
                           (info.path.lexically_normal() == norm_keep);
        }

        total_bytes += info.bytes;
        entries.push_back(std::move(info));
    }

    if (total_bytes <= max_bytes) {
        return stats;
    }

    const std::uintmax_t target_bytes =
        (max_bytes / 100ULL) * 80ULL + ((max_bytes % 100ULL) * 80ULL) / 100ULL;
    std::ranges::sort(entries, [](const EntryInfo& a, const EntryInfo& b) {
        if (a.last_used != b.last_used) {
            return a.last_used < b.last_used;
        }
        return a.path.filename().string() < b.path.filename().string();
    });

    for (const auto& entry : entries) {
        if (total_bytes <= target_bytes) {
            break;
        }
        if (entry.is_keep) {
            continue;
        }
        std::error_code rm_ec;
        std::filesystem::remove_all(entry.path, rm_ec);
        if (!rm_ec) {
            ++stats.removed_entries;
            stats.freed_bytes += entry.bytes;
            total_bytes = (total_bytes > entry.bytes) ? (total_bytes - entry.bytes) : 0;
        }
    }
    return stats;
}

StdCachePruneStats clear_std_cache(const std::filesystem::path& cache_root) {
    StdCachePruneStats stats;
    std::error_code ec;
    if (cache_root.empty() || !std::filesystem::is_directory(cache_root, ec) || ec) {
        return stats;
    }
    for (const auto& dirent : std::filesystem::directory_iterator(cache_root, ec)) {
        if (ec) {
            break;
        }
        const auto bytes = compute_dir_bytes(dirent.path());
        std::error_code rm_ec;
        std::filesystem::remove_all(dirent.path(), rm_ec);
        if (!rm_ec) {
            ++stats.removed_entries;
            stats.freed_bytes += bytes;
        }
    }
    return stats;
}

std::filesystem::path resolve_std_cache_dir(const std::filesystem::path& fallback_dir,
                                            std::string_view std_fp) {
    const auto root = resolve_std_cache_root();
    if (root.empty()) {
        return fallback_dir;
    }
    const auto candidate = root / std::string(std_fp);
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

    std::string tool_bin = "llvm-profdata";
#ifdef _WIN32
    if (const auto win_profdata = discover_windows_llvm_tool("llvm-profdata")) {
        tool_bin = win_profdata->string();
    }
#else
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
    for (const auto& cand : kProfdataBins) {
        if (const auto found = argo::fs::exists(std::filesystem::path(cand.probe_path));
            found && *found) {
            tool_bin = std::string(cand.argv0);
            break;
        }
    }
#endif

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

[[nodiscard]] bool ext_iequals(const std::filesystem::path& p, std::string_view want) noexcept {
    const std::string ext = p.extension().string();
    if (ext.size() != want.size()) {
        return false;
    }
    for (std::size_t i = 0; i < ext.size(); ++i) {
        char a = ext[i];
        char b = want[i];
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

[[nodiscard]] bool starts_with_ci(std::string_view s, std::string_view prefix) noexcept {
    if (s.size() < prefix.size()) {
        return false;
    }
    for (std::size_t i = 0; i < prefix.size(); ++i) {
        char a = s[i];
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

[[nodiscard]] std::string locate_pgomgr_exe(const std::map<std::string, std::string>& env_overrides) {
    if (const auto it = env_overrides.find("PATH"); it != env_overrides.end() && !it->second.empty()) {
        if (const auto found = find_windows_executable_in_path("pgomgr.exe", it->second)) {
            return found->string();
        }
    }
    if (const auto found = find_windows_executable_in_path("pgomgr.exe")) {
        return found->string();
    }
    if (const auto it = env_overrides.find("VCToolsInstallDir");
        it != env_overrides.end() && !it->second.empty()) {
        const auto cand =
            std::filesystem::path(it->second) / "bin" / "Hostx64" / "x64" / "pgomgr.exe";
        std::error_code ec;
        if (std::filesystem::is_regular_file(cand, ec) && !ec) {
            return cand.lexically_normal().string();
        }
    }
#ifdef _WIN32
    {
        argo::process::NativeProcessRunner probe_runner;
        if (const auto vs = discover_vs_env(probe_runner)) {
            if (!vs->pgomgr_exe.empty()) {
                return vs->pgomgr_exe.string();
            }
            const auto cand = vs->cl_exe.parent_path() / "pgomgr.exe";
            std::error_code ec;
            if (std::filesystem::is_regular_file(cand, ec) && !ec) {
                return cand.lexically_normal().string();
            }
        }
    }
#endif
    return "pgomgr.exe";
}

} // namespace

std::expected<std::filesystem::path, std::string>
merge_msvc_pgo_profiles(const std::filesystem::path& raw_prof_path,
                        const std::filesystem::path& merged_pgd,
                        const std::map<std::string, std::string>& env_overrides,
                        argo::process::ProcessRunner& runner) {
    std::error_code ec;
    if (!std::filesystem::exists(raw_prof_path, ec) || ec) {
        return std::unexpected(
            std::format("MSVC PGO profile path '{}' does not exist", raw_prof_path.string()));
    }

    std::filesystem::path src_pgd;
    std::vector<std::filesystem::path> pgc_files;

    if (std::filesystem::is_regular_file(raw_prof_path, ec) && !ec) {
        if (!ext_iequals(raw_prof_path, ".pgd")) {
            return std::unexpected(std::format(
                "MSVC PGO profile file '{}' is not a .pgd database (expected a .pgd file or "
                "directory containing .pgd/.pgc files)",
                raw_prof_path.string()));
        }
        src_pgd = raw_prof_path;
        const auto parent = raw_prof_path.parent_path();
        if (!parent.empty()) {
            std::vector<std::filesystem::path> all_pgcs;
            std::vector<std::filesystem::path> matching_pgcs;
            std::size_t pgd_count = 0;
            const std::string stem_prefix = raw_prof_path.stem().string() + "!";
            std::error_code dir_ec;
            for (const auto& entry : std::filesystem::directory_iterator(parent, dir_ec)) {
                if (dir_ec) {
                    break;
                }
                std::error_code fe;
                if (!entry.is_regular_file(fe) || fe) {
                    continue;
                }
                if (ext_iequals(entry.path(), ".pgd")) {
                    ++pgd_count;
                } else if (ext_iequals(entry.path(), ".pgc")) {
                    all_pgcs.push_back(entry.path());
                    if (starts_with_ci(entry.path().filename().string(), stem_prefix)) {
                        matching_pgcs.push_back(entry.path());
                    }
                }
            }
            pgc_files = (pgd_count > 1 && !matching_pgcs.empty()) ? std::move(matching_pgcs)
                                                                  : std::move(all_pgcs);
            std::ranges::sort(pgc_files);
        }
        if (pgc_files.empty()) {
            const auto sz = std::filesystem::file_size(src_pgd, ec);
            if (ec || sz == 0) {
                return std::unexpected(std::format(
                    "MSVC PGO profile database '{}' is empty or unreadable", src_pgd.string()));
            }
            return src_pgd;
        }
    } else if (std::filesystem::is_directory(raw_prof_path, ec) && !ec) {
        std::vector<std::filesystem::path> pgds;
        for (const auto& entry : std::filesystem::recursive_directory_iterator(raw_prof_path, ec)) {
            if (ec) {
                return std::unexpected(std::format("failed to scan MSVC PGO profile dir '{}': {}",
                                                   raw_prof_path.string(), ec.message()));
            }
            std::error_code fe;
            if (!entry.is_regular_file(fe) || fe) {
                continue;
            }
            if (ext_iequals(entry.path(), ".pgd")) {
                pgds.push_back(entry.path());
            } else if (ext_iequals(entry.path(), ".pgc")) {
                pgc_files.push_back(entry.path());
            }
        }
        std::ranges::sort(pgds);
        std::ranges::sort(pgc_files);

        if (pgds.empty()) {
            return std::unexpected(std::format(
                "no .pgd profile database found in '{}' (build with MSVC PGO generate first to "
                "produce a .pgd file)",
                raw_prof_path.string()));
        }
        src_pgd = pgds.front();
        if (pgds.size() > 1 && !merged_pgd.empty()) {
            for (const auto& cand : pgds) {
                std::error_code eq_ec;
                if (!std::filesystem::equivalent(cand, merged_pgd, eq_ec) || eq_ec) {
                    src_pgd = cand;
                    break;
                }
            }
        }
        if (pgc_files.empty()) {
            const auto sz = std::filesystem::file_size(src_pgd, ec);
            if (ec || sz == 0) {
                return std::unexpected(std::format(
                    "MSVC PGO profile database '{}' is empty or unreadable", src_pgd.string()));
            }
            return src_pgd;
        }
    } else {
        return std::unexpected(
            std::format("MSVC PGO profile path '{}' is neither a file nor directory",
                        raw_prof_path.string()));
    }

    if (const auto parent = merged_pgd.parent_path(); !parent.empty()) {
        if (auto mk = argo::fs::create_directories(parent); !mk) {
            return std::unexpected(mk.error());
        }
    }

    auto tmp_pgd = detail::make_unique_tmp_path(merged_pgd);
    tmp_pgd += ".pgd";
    std::filesystem::copy_file(src_pgd, tmp_pgd, std::filesystem::copy_options::overwrite_existing,
                               ec);
    if (ec) {
        return std::unexpected(std::format("failed to stage '{}' to '{}': {}", src_pgd.string(),
                                           tmp_pgd.string(), ec.message()));
    }

    const std::string pgomgr_bin = locate_pgomgr_exe(env_overrides);
    for (const auto& pgc : pgc_files) {
        std::vector<std::string> args = {pgomgr_bin, "/merge", pgc.string(), tmp_pgd.string()};
        if (auto r = detail::run_checked(runner, std::move(args), "merge MSVC PGO profile",
                                         env_overrides);
            !r) {
            std::error_code rm_ec;
            std::filesystem::remove(tmp_pgd, rm_ec);
            return std::unexpected(r.error());
        }
    }

    std::filesystem::rename(tmp_pgd, merged_pgd, ec);
    if (ec) {
        std::error_code rm_ec;
        std::filesystem::remove(tmp_pgd, rm_ec);
        return std::unexpected(
            std::format("failed to commit '{}': {}", merged_pgd.string(), ec.message()));
    }
    return merged_pgd;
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

#ifndef _WIN32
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
#endif

} // namespace

std::expected<ClangConfig, std::string> discover_clang_config() {
#ifdef _WIN32
    const auto env_cxx = get_nonempty_env("ARGO_CXX");
    const auto env_std_cppm = get_nonempty_env("ARGO_STD_CPPM");

    argo::process::NativeProcessRunner runner;
    const auto vs = discover_vs_env(runner);
    const std::filesystem::path vs_install_dir = vs ? vs->install_dir : std::filesystem::path{};
    const auto llvm_tools = discover_windows_llvm_tools(vs_install_dir);

    std::string compiler;
    if (env_cxx) {
        compiler = *env_cxx;
    } else if (!llvm_tools.clangxx_exe.empty()) {
        compiler = llvm_tools.clangxx_exe.string();
    } else {
        return std::unexpected(
            "could not locate clang++.exe on Windows (install LLVM or Visual Studio "
            "C++ Clang tools, or set ARGO_CXX)");
    }

    std::filesystem::path std_path;
    if (env_std_cppm && path_exists(std::filesystem::path(*env_std_cppm))) {
        std_path = std::filesystem::path(*env_std_cppm);
    } else if (vs && !vs->std_ixx.empty() && path_exists(vs->std_ixx)) {
        std_path = vs->std_ixx;
    } else {
        return std::unexpected(
            vs ? std::format("found clang++ at '{}' but MSVC STL 'std.ixx' was not found",
                             compiler)
               : std::format("found clang++ at '{}' but Visual Studio / MSVC STL discovery "
                             "failed: {}",
                             compiler, vs.error()));
    }

    std::string linker;
    if (!llvm_tools.lld_link_exe.empty()) {
        linker = "lld";
    }

    std::string archiver;
    if (!llvm_tools.llvm_lib_exe.empty()) {
        archiver = llvm_tools.llvm_lib_exe.string();
    } else if (vs && !vs->lib_exe.empty() && path_exists(vs->lib_exe)) {
        archiver = vs->lib_exe.string();
    } else if (!llvm_tools.llvm_ar_exe.empty()) {
        archiver = llvm_tools.llvm_ar_exe.string();
    } else {
        archiver = "llvm-lib";
    }

    ClangConfig cfg;
    cfg.compiler = std::move(compiler);
    cfg.std_cppm = std::move(std_path);
    cfg.linker = std::move(linker);
    cfg.use_global_std_cache = true;
    cfg.msvc_abi = true;
    cfg.env_overrides = vs ? vs->env_overrides : std::map<std::string, std::string>{};
    cfg.archiver = std::move(archiver);
    return cfg;
#else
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
#endif
}

ClangToolchain::ClangToolchain(ClangConfig config) : config_(std::move(config)) {}

std::expected<CompileOptions, std::string>
ClangToolchain::canonicalize_compile_options(const CompileOptions& opts,
                                             argo::process::ProcessRunner& runner) const {
    return detail::canonicalize_native_arch_options_impl(opts, config_.compiler,
                                                         /*is_gcc=*/false, runner,
                                                         config_.env_overrides);
}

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
    const std::string std_flag = cxx_std_flag(opts);
    std::string payload = std::format(
        "clang|{}|{}|{}|{}|O{}|g{}|T{}|pic{}|lto{}|pgog{}|pgou{}|pgom{}|rbmi2", config_.compiler,
        config_.linker, config_.std_cppm.string(), std_flag, opts.opt_level, opts.debug ? 1 : 0,
        opts.target_triple, opts.pic ? 1 : 0, detail::normalize_lto_mode(opts.lto),
        opts.pgo_generate ? 1 : 0, opts.pgo_use.string(), pgo_meta);
    if (config_.msvc_abi) {
        payload += "|msvc-abi|crt=";
        payload += detail::crt_fingerprint_token(opts);
    }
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
    const std::string std_flag = cxx_std_flag(opts);
    const int eff_opt = std::clamp(opts.opt_level, 0, 3);
    std::string payload =
        std::format("clang-std-v2|{}|{}|-O{}|g{}", config_.compiler, config_.std_cppm.string(),
                    eff_opt, opts.debug ? 1 : 0);
    if (config_.msvc_abi) {
        payload += "\x1f" "msvc-abi" "\x1f";
        payload += detail::effective_clang_ms_runtime_flag(opts);
    }
    if (std_flag != "-std=c++23") {
        payload += '\x1f';
        payload += std_flag;
    }
    if (!opts.target_triple.empty()) {
        payload += "\x1f--target=";
        payload += opts.target_triple;
    }
    if (opts.pic && !config_.msvc_abi) {
        payload += "\x1f-fPIC";
    }
    if (const auto lto = detail::normalize_lto_mode(opts.lto); !lto.empty()) {
        payload += "\x1f-flto=";
        payload += lto;
    }

    std::set<std::string, std::less<>> compat_tokens;
    for (std::size_t i = 0; i < opts.flags.size(); ++i) {
        if (i + 3 < opts.flags.size() && opts.flags[i] == "-Xclang" &&
            opts.flags[i + 1] == "-target-feature" && opts.flags[i + 2] == "-Xclang") {
            compat_tokens.insert("-Xclang\x1f-target-feature\x1f-Xclang\x1f" + opts.flags[i + 3]);
            i += 3;
            continue;
        }
        const auto& flag = opts.flags[i];
        if (config_.msvc_abi && flag.starts_with("-fms-runtime-lib=")) {
            // Already captured in `effective_clang_ms_runtime_flag(opts)`.
            continue;
        }
        if (detail::is_pcm_compat_flag(flag) ||
            (config_.msvc_abi && flag.starts_with("-D") &&
             detail::is_msvc_bmi_compat_define(flag.substr(2)))) {
            compat_tokens.insert(flag);
        }
    }
    if (config_.msvc_abi) {
        for (const auto& def : opts.defines) {
            if (detail::is_msvc_bmi_compat_define(def)) {
                compat_tokens.insert("-D" + def);
            }
        }
    }
    for (const auto& tok : compat_tokens) {
        payload += '\x1f';
        payload += tok;
    }
    return std::format("{:016x}", fnv1a_64(payload));
}

std::vector<std::string> ClangToolchain::module_compile_args(
    const std::filesystem::path& source_cppm, const std::filesystem::path& output_pcm,
    std::span<const ModuleMapping> module_deps, const CompileOptions& opts) const {
    std::vector<std::string> args = {config_.compiler, cxx_std_flag(opts)};
    if (!config_.msvc_abi) {
        args.emplace_back("-stdlib=libc++");
    }
    append_user_compile_flags(args, opts, /*include_codegen_opt=*/false, config_.msvc_abi);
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
    std::vector<std::string> args = {config_.compiler, cxx_std_flag(opts)};
    if (!config_.msvc_abi) {
        args.emplace_back("-stdlib=libc++");
    }
    append_user_compile_flags(args, opts, /*include_codegen_opt=*/true, config_.msvc_abi);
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
    if (opts.pic && !config_.msvc_abi) {
        args.push_back("-fPIC");
    }
    if (config_.msvc_abi && !detail::has_explicit_clang_ms_runtime_flag(opts.flags)) {
        args.emplace_back(detail::clang_ms_runtime_flag(opts));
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
    if (!cxx_standard_supports_import_std(opts.cxx_standard)) {
        return std::unexpected(std::format(
            "C++ standard '{}' does not support 'import std;' (requires C++23 or later)",
            opts.cxx_standard));
    }
    if (auto r = argo::fs::create_directories(out_dir); !r) {
        return std::unexpected(r.error());
    }
    StdModulePaths paths{out_dir / "std.pcm",
                         out_dir / (config_.msvc_abi ? "std.obj" : "std.o")};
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

    // Single-invocation Reduced BMI + object compilation for `std.cppm`/`std.ixx`.
    std::vector<std::string> args = {config_.compiler, cxx_std_flag(opts)};
    if (!config_.msvc_abi) {
        args.emplace_back("-stdlib=libc++");
    }
    append_codegen_flags(args, opts, /*include_pgo=*/false, /*include_preprocessor_defines=*/true,
                         config_.msvc_abi);
    args.push_back("-Wno-reserved-module-identifier");
    if (config_.msvc_abi) {
        args.push_back("-Wno-include-angled-in-module-purview");
        args.push_back("-Wno-deprecated-declarations");
    }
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
    const std::size_t preserve = opts.wrapper.empty() ? 1 : 2;
    if (auto r = detail::run_checked(runner, std::move(args), "compile std module",
                                     config_.env_overrides, config_.msvc_abi,
                                     detail::ResponseFileSyntax::Gnu, preserve);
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

std::expected<bool, std::string> ClangToolchain::precompile_module(
    const std::filesystem::path& source_cppm, const std::filesystem::path& output_pcm,
    std::span<const ModuleMapping> module_deps, const CompileOptions& opts,
    argo::process::ProcessRunner& runner) const {
    const auto tmp_pcm = detail::make_unique_tmp_path(output_pcm);
    auto args = module_compile_args(source_cppm, tmp_pcm, module_deps, opts);
    detail::prepend_wrapper(args, opts);
    const std::size_t preserve = opts.wrapper.empty() ? 1 : 2;
    if (auto r = detail::run_checked(runner, std::move(args), "precompile module",
                                     config_.env_overrides, config_.msvc_abi,
                                     detail::ResponseFileSyntax::Gnu, preserve);
        !r) {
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
    std::vector<std::string> args = {config_.compiler, cxx_std_flag(opts)};
    if (!config_.msvc_abi) {
        args.emplace_back("-stdlib=libc++");
    }
    append_user_compile_flags(args, opts, /*include_codegen_opt=*/true, config_.msvc_abi);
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
    const std::size_t preserve = opts.wrapper.empty() ? 1 : 2;
    if (auto r = detail::run_checked(runner, std::move(args), "compile module",
                                     config_.env_overrides, config_.msvc_abi,
                                     detail::ResponseFileSyntax::Gnu, preserve);
        !r) {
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
    append_codegen_flags(args, opts, /*include_pgo=*/true, /*include_preprocessor_defines=*/false,
                         config_.msvc_abi);
    append_module_files(args, module_deps);
    args.push_back("-c");
    args.push_back(input_pcm.string());
    args.push_back("-o");
    args.push_back(output_obj.string());
    detail::prepend_wrapper(args, opts);
    const std::size_t preserve = opts.wrapper.empty() ? 1 : 2;
    return detail::run_checked(runner, std::move(args), "compile module object",
                               config_.env_overrides, config_.msvc_abi,
                               detail::ResponseFileSyntax::Gnu, preserve);
}

std::expected<void, std::string> ClangToolchain::compile_source(
    const std::filesystem::path& source, const std::filesystem::path& output_obj,
    std::span<const ModuleMapping> module_deps, const CompileOptions& opts,
    argo::process::ProcessRunner& runner) const {
    auto args = source_compile_args(source, output_obj, module_deps, opts);
    detail::prepend_wrapper(args, opts);
    const std::size_t preserve = opts.wrapper.empty() ? 1 : 2;
    return detail::run_checked(runner, std::move(args), "compile source", config_.env_overrides,
                               config_.msvc_abi, detail::ResponseFileSyntax::Gnu, preserve);
}

std::expected<void, std::string>
ClangToolchain::compile_c_source(const std::filesystem::path& source_c,
                                 const std::filesystem::path& output_obj,
                                 const CompileOptions& opts, argo::process::ProcessRunner& runner,
                                 const std::filesystem::path& depfile) const {
    auto args = c_source_compile_args(source_c, output_obj, opts, depfile);
    detail::prepend_wrapper(args, opts);
    const std::size_t preserve = opts.wrapper.empty() ? 1 : 2;
    return detail::run_checked(runner, std::move(args), "compile C source", config_.env_overrides,
                               config_.msvc_abi, detail::ResponseFileSyntax::Gnu, preserve);
}

std::expected<void, std::string>
ClangToolchain::check_source(const std::filesystem::path& source,
                             std::span<const ModuleMapping> module_deps, const CompileOptions& opts,
                             argo::process::ProcessRunner& runner) const {
    std::vector<std::string> args = {config_.compiler, cxx_std_flag(opts)};
    if (!config_.msvc_abi) {
        args.emplace_back("-stdlib=libc++");
    }
    append_user_compile_flags(args, opts, /*include_codegen_opt=*/false, config_.msvc_abi);
    append_module_files(args, module_deps);
    args.push_back("-fsyntax-only");
    args.push_back(source.string());
    detail::prepend_wrapper(args, opts);
    const std::size_t preserve = opts.wrapper.empty() ? 1 : 2;
    return detail::run_checked(runner, std::move(args), "check source", config_.env_overrides,
                               config_.msvc_abi, detail::ResponseFileSyntax::Gnu, preserve);
}

std::expected<void, std::string>
ClangToolchain::link_executable(std::span<const std::filesystem::path> objects,
                                const std::filesystem::path& output_exe, const CompileOptions& opts,
                                argo::process::ProcessRunner& runner) const {
    if (objects.empty()) {
        return std::unexpected("no object files to link");
    }
    std::vector<std::string> args = {config_.compiler};
    if (!config_.msvc_abi) {
        args.emplace_back("-stdlib=libc++");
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
    if (config_.msvc_abi && detail::normalize_lto_mode(opts.lto) == "thin" &&
        (config_.linker == "lld" || config_.linker.find("lld") != std::string::npos)) {
        const auto cache_dir = detail::resolve_thinlto_cache_dir(opts, output_exe);
        args.push_back("-Wl,/lldltocache:" + cache_dir.string());
    }
    append_clang_pgo_flags(args, opts);
    if (config_.msvc_abi && !detail::has_explicit_clang_ms_runtime_flag(opts.flags)) {
        args.emplace_back(detail::clang_ms_runtime_flag(opts));
    }
    bool has_sanitizer = false;
    std::string_view effective_ms_rt =
        config_.msvc_abi ? detail::clang_ms_runtime_flag(opts) : std::string_view{};
    for (const auto& flag : opts.flags) {
        if (flag.starts_with("-fsanitize=")) {
            has_sanitizer = true;
            args.push_back(flag);
        } else if (config_.msvc_abi && flag.starts_with("-fms-runtime-lib=")) {
            effective_ms_rt = flag;
            args.push_back(flag);
        }
    }
    // Under Windows MSVC ABI, `clang++` selects `clang_rt.asan_static_runtime_thunk` and
    // `-defaultlib:libcmt` unless `-D_DLL` is passed at link time; match dynamic CRT objects
    // so ASan links the dynamic runtime thunk without duplicate `calloc` symbols in `ucrt.lib`.
    if (config_.msvc_abi && has_sanitizer &&
        (effective_ms_rt == "-fms-runtime-lib=dll" ||
         effective_ms_rt == "-fms-runtime-lib=dll_dbg")) {
        args.emplace_back("-D_DLL");
        args.emplace_back(effective_ms_rt == "-fms-runtime-lib=dll_dbg"
                              ? "-Wl,/NODEFAULTLIB:libcmtd"
                              : "-Wl,/NODEFAULTLIB:libcmt");
    }
    args.reserve(args.size() + objects.size() + opts.link_dirs.size() + opts.link_flags.size() +
                 opts.links.size() + 2);
    for (const auto& obj : objects) {
        args.push_back(obj.string());
    }
    detail::append_link_dirs_and_libs(args, opts, config_.msvc_abi);
    args.push_back("-o");
    args.push_back(output_exe.string());

    return detail::run_checked(runner, std::move(args), "link executable", config_.env_overrides,
                               config_.msvc_abi, detail::ResponseFileSyntax::Gnu, 1);
}

std::expected<void, std::string>
ClangToolchain::link_shared_lib(std::span<const std::filesystem::path> objects,
                                const std::filesystem::path& output_so, const CompileOptions& opts,
                                argo::process::ProcessRunner& runner) const {
    if (objects.empty()) {
        return std::unexpected("no object files to link");
    }
    std::vector<std::string> args = {config_.compiler};
    if (!config_.msvc_abi) {
        args.emplace_back("-stdlib=libc++");
    }
    args.emplace_back("-shared");
    if (config_.msvc_abi) {
        auto implib = output_so;
        implib.replace_extension(".lib");
        args.push_back("-Wl,/IMPLIB:" + implib.string());
    } else if (const auto fname = output_so.filename().string(); !fname.empty()) {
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
    if (config_.msvc_abi && detail::normalize_lto_mode(opts.lto) == "thin" &&
        (config_.linker == "lld" || config_.linker.find("lld") != std::string::npos)) {
        const auto cache_dir = detail::resolve_thinlto_cache_dir(opts, output_so);
        args.push_back("-Wl,/lldltocache:" + cache_dir.string());
    }
    append_clang_pgo_flags(args, opts);
    if (config_.msvc_abi && !detail::has_explicit_clang_ms_runtime_flag(opts.flags)) {
        args.emplace_back(detail::clang_ms_runtime_flag(opts));
    }
    bool has_sanitizer = false;
    std::string_view effective_ms_rt =
        config_.msvc_abi ? detail::clang_ms_runtime_flag(opts) : std::string_view{};
    for (const auto& flag : opts.flags) {
        if (flag.starts_with("-fsanitize=")) {
            has_sanitizer = true;
            args.push_back(flag);
        } else if (config_.msvc_abi && flag.starts_with("-fms-runtime-lib=")) {
            effective_ms_rt = flag;
            args.push_back(flag);
        }
    }
    if (config_.msvc_abi && has_sanitizer &&
        (effective_ms_rt == "-fms-runtime-lib=dll" ||
         effective_ms_rt == "-fms-runtime-lib=dll_dbg")) {
        args.emplace_back("-D_DLL");
        args.emplace_back(effective_ms_rt == "-fms-runtime-lib=dll_dbg"
                              ? "-Wl,/NODEFAULTLIB:libcmtd"
                              : "-Wl,/NODEFAULTLIB:libcmt");
    }
    args.reserve(args.size() + objects.size() + opts.link_dirs.size() + opts.link_flags.size() +
                 opts.links.size() + 2);
    for (const auto& obj : objects) {
        args.push_back(obj.string());
    }
    detail::append_link_dirs_and_libs(args, opts, config_.msvc_abi);
    args.push_back("-o");
    args.push_back(output_so.string());

    return detail::run_checked(runner, std::move(args), "link shared library",
                               config_.env_overrides, config_.msvc_abi,
                               detail::ResponseFileSyntax::Gnu, 1);
}

namespace {

[[nodiscard]] bool is_msvc_lib_archiver(std::string_view archiver) noexcept {
    const auto sep = archiver.find_last_of("/\\");
    const std::string_view fname =
        (sep == std::string_view::npos) ? archiver : archiver.substr(sep + 1);
    std::string low;
    low.reserve(fname.size());
    for (const char c : fname) {
        low.push_back((c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c);
    }
    return low == "lib" || low == "lib.exe" || low == "llvm-lib" || low == "llvm-lib.exe";
}

} // namespace

std::expected<void, std::string>
ClangToolchain::archive_static_lib(std::span<const std::filesystem::path> objects,
                                   const std::filesystem::path& output_archive,
                                   argo::process::ProcessRunner& runner) const {
    if (objects.empty()) {
        return std::unexpected("no object files to archive");
    }

    // Remove any pre-existing archive before creating a thin/COFF archive.
    std::error_code ec;
    std::filesystem::remove(output_archive, ec);

    if (config_.msvc_abi) {
        const std::string archiver = config_.archiver.empty() ? "llvm-lib" : config_.archiver;
        if (is_msvc_lib_archiver(archiver)) {
            std::vector<std::string> args = {archiver, "/nologo",
                                             "/OUT:" + output_archive.string()};
            args.reserve(args.size() + objects.size());
            for (const auto& obj : objects) {
                args.push_back(obj.string());
            }
            return detail::run_checked(runner, std::move(args), "archive static library",
                                       config_.env_overrides, /*allow_rsp_spill=*/true,
                                       detail::ResponseFileSyntax::Windows, 1);
        }
        std::vector<std::string> args = {archiver, "rcs", output_archive.string()};
        args.reserve(args.size() + objects.size());
        for (const auto& obj : objects) {
            args.push_back(obj.string());
        }
        return detail::run_checked(runner, std::move(args), "archive static library",
                                   config_.env_overrides, /*allow_rsp_spill=*/true,
                                   detail::ResponseFileSyntax::Gnu, 1);
    }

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

    // Remove any pre-existing archive (including thin archives) before creating a standalone archive.
    std::error_code ec;
    std::filesystem::remove(output_archive, ec);

    if (config_.msvc_abi) {
        const std::string archiver = config_.archiver.empty() ? "llvm-lib" : config_.archiver;
        if (is_msvc_lib_archiver(archiver)) {
            std::vector<std::string> args = {archiver, "/nologo",
                                             "/OUT:" + output_archive.string()};
            args.reserve(args.size() + objects.size());
            for (const auto& obj : objects) {
                args.push_back(obj.string());
            }
            return detail::run_checked(runner, std::move(args),
                                       "archive standalone static library", config_.env_overrides,
                                       /*allow_rsp_spill=*/true,
                                       detail::ResponseFileSyntax::Windows, 1);
        }
        std::vector<std::string> args = {archiver, "rcs", output_archive.string()};
        args.reserve(args.size() + objects.size());
        for (const auto& obj : objects) {
            args.push_back(obj.string());
        }
        return detail::run_checked(runner, std::move(args), "archive standalone static library",
                                   config_.env_overrides, /*allow_rsp_spill=*/true,
                                   detail::ResponseFileSyntax::Gnu, 1);
    }

    std::vector<std::string> args = {"ar", "rcs", output_archive.string()};
    args.reserve(args.size() + objects.size());
    for (const auto& obj : objects) {
        args.push_back(obj.string());
    }

    return detail::run_checked(runner, std::move(args), "archive standalone static library");
}

} // namespace argo::toolchain
