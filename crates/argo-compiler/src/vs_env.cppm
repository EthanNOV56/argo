export module argo.toolchain.vs_env;

import std;
import argo.fs;
import argo.json;
import argo.process;
import argo.sha256;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.toolchain.vs_env`)
// Shared Visual Studio / MSVC / Windows SDK environment discovery, disk-backed
// snapshot caching, and Windows LLVM/Clang tool discovery.
// Pure ISO C++23 (no `<windows.h>`): delegates subprocesses through
// `argo::process::ProcessRunner` and never mutates the global process environment.
// ---------------------------------------------------------------------------

export namespace argo::toolchain {

struct VsEnv {
    std::filesystem::path cl_exe;
    std::filesystem::path link_exe;
    std::filesystem::path lib_exe;
    std::filesystem::path std_ixx;
    std::filesystem::path install_dir;
    std::string msvc_version;
    // Isolated environment overrides (INCLUDE, LIB, LIBPATH, PATH, VCToolsInstallDir,
    // WindowsSdkDir, etc.) passed via `CommandSpec::env_overrides`. Empty when the
    // active process already runs inside a Visual Studio Developer Shell.
    std::map<std::string, std::string> env_overrides;
    // Optional companion `pgomgr.exe` alongside `cl.exe` for native MSVC PGO merging.
    std::filesystem::path pgomgr_exe = {};
    // Cached `/std:c++23preview` probe result persisted in the `vs_env` disk snapshot.
    std::optional<bool> supports_cpp23preview = std::nullopt;
    // Canonical target architecture ("amd64", "arm64", "x86") and `cl.exe` metadata
    // persisted so fast-path disk cache lookup can validate snapshots without `vswhere.exe`.
    std::string arch = {};
    std::int64_t cl_mtime_ns = 0;
    std::uintmax_t cl_size = 0;
};

struct WindowsLlvmTools {
    std::filesystem::path clangxx_exe;
    std::filesystem::path clang_exe;
    std::filesystem::path clang_cl_exe;
    std::filesystem::path clang_scan_deps_exe;
    std::filesystem::path lld_link_exe;
    std::filesystem::path llvm_lib_exe;
    std::filesystem::path llvm_ar_exe;
    std::filesystem::path llvm_profdata_exe;
};

// Resolves the directory storing VS environment snapshot JSON files:
//   %ARGO_CACHE_DIR%/vs_env -> %LOCALAPPDATA%/argo/cache/vs_env -> %USERPROFILE%/.argo/cache/vs_env
// Returns an empty path when caching is disabled (`ARGO_CACHE_DIR=off|none|0`).
[[nodiscard]] std::filesystem::path resolve_vs_env_cache_root();

// Computes a deterministic 16-char hex cache key from (install_dir, msvc_version,
// arch, cl.exe metadata) so VS updates automatically invalidate cached snapshots.
[[nodiscard]] std::string compute_vs_env_cache_key(
    const std::filesystem::path& install_dir, std::string_view msvc_version, std::string_view arch,
    std::optional<argo::fs::FileMeta> cl_meta = std::nullopt);

// Parses `vswhere.exe -format json` output and extracts the latest installationPath.
[[nodiscard]] std::expected<std::filesystem::path, std::string>
parse_vswhere_install_path(std::string_view json_text);

// Parses `cmd.exe` `set` output lines (`KEY=VALUE`) and retains the VS/MSVC/SDK
// environment variables required for compilation and linking.
[[nodiscard]] std::map<std::string, std::string>
parse_windows_set_output(std::string_view set_stdout);

// Loads a previously cached `VsEnv` snapshot JSON file from disk.
[[nodiscard]] std::optional<VsEnv> load_vs_env_cache(const std::filesystem::path& cache_file);

// Atomically persists a `VsEnv` snapshot JSON file to disk.
[[nodiscard]] std::expected<void, std::string>
save_vs_env_cache(const std::filesystem::path& cache_file, const VsEnv& env);

// Persists a probed `/std:c++23preview` capability flag into the matching `vs_env`
// disk snapshot (best-effort, non-fatal) and updates the in-process memory cache.
void persist_vs_env_cpp23preview(const VsEnv& env, bool supported,
                                 const std::filesystem::path& cache_dir_override = {});

// Clears the in-process `VsEnv` discovery cache (primarily for unit tests).
void clear_vs_env_memory_cache();

// Searches `PATH` (or `path_env_override` when non-empty) for `exe_name` using
// `;` on Windows (`:` on POSIX), stripping optional surrounding quotes on entries.
[[nodiscard]] std::optional<std::filesystem::path>
find_windows_executable_in_path(std::string_view exe_name,
                                std::string_view path_env_override = {});

// Discovers a Windows LLVM/Clang tool (`clang++`, `clang-cl`, `clang-scan-deps`,
// `lld-link`, `llvm-lib`, `llvm-ar`, `llvm-profdata`) across `PATH`, Visual Studio
// `VC\Tools\Llvm\x64\bin`, and standard `C:\Program Files\LLVM\bin` roots.
[[nodiscard]] std::optional<std::filesystem::path>
discover_windows_llvm_tool(std::string_view tool_name,
                           const std::filesystem::path& vs_install_dir = {});

// Discovers all common LLVM/Clang companion binaries on Windows.
[[nodiscard]] WindowsLlvmTools
discover_windows_llvm_tools(const std::filesystem::path& vs_install_dir = {});

// Returns the primary MSVC AddressSanitizer runtime thunk library filename
// for `arch` (e.g. `clang_rt.asan_dynamic_runtime_thunk-x86_64.lib`).
[[nodiscard]] std::string msvc_asan_runtime_lib_name(std::string_view arch = "amd64");

// Searches `lib_dirs` in order for the MSVC AddressSanitizer runtime libraries
// (`clang_rt.asan_dynamic_runtime_thunk-<arch>.lib` or `clang_rt.asan_dynamic-<arch>.lib`).
[[nodiscard]] std::optional<std::filesystem::path>
find_msvc_asan_runtime_in_dirs(std::span<const std::filesystem::path> lib_dirs,
                               std::string_view arch = "amd64");

// Searches `<vs.cl_exe>/../../../../lib/<arch>` (i.e. `VC\Tools\MSVC\<ver>\lib\x64`)
// and all `;`-delimited entries in `vs.env_overrides["LIB"]` (or process `LIB` when
// running inside an active VS Developer Shell) for the MSVC AddressSanitizer runtime.
[[nodiscard]] std::optional<std::filesystem::path>
find_msvc_asan_runtime(const VsEnv& vs);

// Discovers Visual Studio / MSVC / Windows SDK tools and environment overrides.
// Fast path: reuses active VS Developer Shell (`cl.exe` on PATH + `INCLUDE` + `LIB`)
// with 0 subprocesses. Fallback: uses `vswhere.exe` + disk cache + one-shot
// `vcvarsall.bat` / `VsDevCmd.bat` capture.
[[nodiscard]] std::expected<VsEnv, std::string>
discover_vs_env(argo::process::ProcessRunner& runner, std::string_view arch = "amd64");

// Extended overload allowing tests to override the disk cache directory and
// optionally bypass the active Developer Shell fast path.
[[nodiscard]] std::expected<VsEnv, std::string>
discover_vs_env(argo::process::ProcessRunner& runner,
                const std::filesystem::path& cache_dir_override, std::string_view arch = "amd64",
                bool allow_fast_path = true);

} // namespace argo::toolchain

// ---------------------------------------------------------------------------
// Implementations
// ---------------------------------------------------------------------------

namespace argo::toolchain {

namespace {

[[nodiscard]] std::optional<std::string> get_nonempty_env(const char* name) {
    const char* val = std::getenv(name);
    if (val == nullptr || val[0] == '\0') {
        return std::nullopt;
    }
    return std::string(val);
}

[[nodiscard]] std::string to_ascii_lower(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (const char c : sv) {
        if (c >= 'A' && c <= 'Z') {
            out.push_back(static_cast<char>(c - 'A' + 'a'));
        } else {
            out.push_back(c);
        }
    }
    return out;
}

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

[[nodiscard]] bool is_regular_file_noexcept(const std::filesystem::path& p) noexcept {
    std::error_code ec;
    return !p.empty() && std::filesystem::is_regular_file(p, ec) && !ec;
}

[[nodiscard]] bool is_directory_noexcept(const std::filesystem::path& p) noexcept {
    std::error_code ec;
    return !p.empty() && std::filesystem::is_directory(p, ec) && !ec;
}

// Parses dot-separated numeric version components (e.g. "14.50.35717") for descending sort.
[[nodiscard]] std::vector<std::uint64_t> parse_numeric_version(std::string_view text) {
    std::vector<std::uint64_t> parts;
    std::size_t pos = 0;
    while (pos < text.size()) {
        const auto dot = text.find('.', pos);
        const auto seg =
            (dot == std::string_view::npos) ? text.substr(pos) : text.substr(pos, dot - pos);
        std::uint64_t val = 0;
        const auto [ptr, ec] = std::from_chars(seg.data(), seg.data() + seg.size(), val);
        if (ec != std::errc{} || ptr != seg.data() + seg.size()) {
            return {};
        }
        parts.push_back(val);
        if (dot == std::string_view::npos) {
            break;
        }
        pos = dot + 1;
    }
    return parts;
}

[[nodiscard]] bool version_greater(std::string_view a, std::string_view b) {
    const auto va = parse_numeric_version(a);
    const auto vb = parse_numeric_version(b);
    if (!va.empty() && !vb.empty()) {
        const std::size_t n = std::max(va.size(), vb.size());
        for (std::size_t i = 0; i < n; ++i) {
            const std::uint64_t pa = (i < va.size()) ? va[i] : 0;
            const std::uint64_t pb = (i < vb.size()) ? vb[i] : 0;
            if (pa != pb) {
                return pa > pb;
            }
        }
        return false;
    }
    return a > b;
}

struct ArchSpec {
    std::string_view canonical;      // "amd64", "arm64", "x86"
    std::string_view vcvars_arg;     // "x64", "amd64_arm64", "amd64_x86"
    std::string_view vsdevcmd_arch;  // "amd64", "arm64", "x86"
    std::string_view target_bin_dir; // "x64", "arm64", "x86"
};

[[nodiscard]] ArchSpec normalize_arch_spec(std::string_view arch) noexcept {
    const std::string low = to_ascii_lower(arch);
    if (low == "arm64" || low == "aarch64") {
        return ArchSpec{"arm64", "amd64_arm64", "arm64", "arm64"};
    }
    if (low == "x86" || low == "i686" || low == "win32") {
        return ArchSpec{"x86", "amd64_x86", "x86", "x86"};
    }
    return ArchSpec{"amd64", "x64", "amd64", "x64"};
}

[[nodiscard]] std::string_view msvc_asan_arch_suffix(const ArchSpec& spec) noexcept {
    if (spec.canonical == "arm64") {
        return "aarch64";
    }
    if (spec.canonical == "x86") {
        return "i386";
    }
    return "x86_64";
}

[[nodiscard]] std::string ensure_exe_suffix(std::string_view tool_name) {
#ifdef _WIN32
    const std::string low = to_ascii_lower(tool_name);
    if (low.ends_with(".exe") || low.ends_with(".cmd") || low.ends_with(".bat")) {
        return std::string(tool_name);
    }
    return std::string(tool_name) + ".exe";
#else
    return std::string(tool_name);
#endif
}

[[nodiscard]] std::optional<std::string_view> canonical_vs_env_key(std::string_view raw_key) {
    struct KeyMapping {
        std::string_view lower;
        std::string_view canonical;
    };
    static constexpr auto kTrackedKeys = std::to_array<KeyMapping>({
        {"include", "INCLUDE"},
        {"lib", "LIB"},
        {"libpath", "LIBPATH"},
        {"path", "PATH"},
        {"vctoolsinstalldir", "VCToolsInstallDir"},
        {"vctoolsversion", "VCToolsVersion"},
        {"vcinstalldir", "VCINSTALLDIR"},
        {"vsinstalldir", "VSINSTALLDIR"},
        {"vscmd_ver", "VSCMD_VER"},
        {"visualstudioversion", "VisualStudioVersion"},
        {"windowssdkdir", "WindowsSdkDir"},
        {"windowssdkversion", "WindowsSDKVersion"},
        {"windowssdklibversion", "WindowsSDKLibVersion"},
        {"ucrtversion", "UCRTVersion"},
        {"universalcrtsdkdir", "UniversalCRTSdkDir"},
        {"frameworkdir", "FrameworkDir"},
        {"frameworkversion", "FrameworkVersion"},
    });
    const std::string low = to_ascii_lower(raw_key);
    for (const auto& entry : kTrackedKeys) {
        if (low == entry.lower) {
            return entry.canonical;
        }
    }
    return std::nullopt;
}

[[nodiscard]] std::optional<std::filesystem::path>
locate_std_ixx_from_cl_or_env(const std::filesystem::path& cl_exe) {
    if (const auto vc_tools = get_nonempty_env("VCToolsInstallDir")) {
        const auto cand = std::filesystem::path(*vc_tools) / "modules" / "std.ixx";
        if (is_regular_file_noexcept(cand)) {
            return cand.lexically_normal();
        }
    }

    // Standard layout: <VS>\VC\Tools\MSVC\<ver>\bin\Hostx64\x64\cl.exe
    // Walk up up to 4 parents checking `<ancestor>/modules/std.ixx`.
    std::filesystem::path cur = cl_exe.parent_path();
    for (int depth = 0; depth < 5 && !cur.empty(); ++depth) {
        const auto cand = cur / "modules" / "std.ixx";
        if (is_regular_file_noexcept(cand)) {
            return cand.lexically_normal();
        }
        const auto next = cur.parent_path();
        if (next == cur) {
            break;
        }
        cur = next;
    }

    if (const auto inc_env = get_nonempty_env("INCLUDE")) {
        std::string_view rem(*inc_env);
        while (!rem.empty()) {
            const auto sep = rem.find(';');
            auto dir = trim_ascii(sep == std::string_view::npos ? rem : rem.substr(0, sep));
            if (dir.size() >= 2 && dir.front() == '"' && dir.back() == '"') {
                dir = dir.substr(1, dir.size() - 2);
            }
            if (!dir.empty()) {
                const auto cand = std::filesystem::path(dir).parent_path() / "modules" / "std.ixx";
                if (is_regular_file_noexcept(cand)) {
                    return cand.lexically_normal();
                }
            }
            if (sep == std::string_view::npos) {
                break;
            }
            rem.remove_prefix(sep + 1);
        }
    }

    return std::nullopt;
}

[[nodiscard]] std::string infer_msvc_version(const std::filesystem::path& std_ixx,
                                             const std::filesystem::path& cl_exe) {
    if (const auto env_ver = get_nonempty_env("VCToolsVersion")) {
        return std::string(trim_ascii(*env_ver));
    }
    // `<toolset>/modules/std.ixx` -> parent().parent().filename() is `<ver>`.
    if (!std_ixx.empty()) {
        const auto mod_dir = std_ixx.parent_path();
        const auto toolset_dir = mod_dir.parent_path();
        if (!toolset_dir.empty() && !toolset_dir.filename().empty()) {
            return toolset_dir.filename().string();
        }
    }
    // Fallback: `<toolset>/bin/Hostx64/x64/cl.exe`
    auto cur = cl_exe.parent_path();
    for (int i = 0; i < 3 && !cur.empty(); ++i) {
        cur = cur.parent_path();
    }
    return cur.filename().string();
}

[[nodiscard]] std::filesystem::path infer_vs_install_dir(const std::filesystem::path& std_ixx) {
    if (const auto vs_dir = get_nonempty_env("VSINSTALLDIR")) {
        std::filesystem::path p(*vs_dir);
        if (is_directory_noexcept(p)) {
            return p.lexically_normal();
        }
    }
    if (const auto vc_dir = get_nonempty_env("VCINSTALLDIR")) {
        std::filesystem::path p = std::filesystem::path(*vc_dir).lexically_normal();
        if (p.filename().empty()) {
            p = p.parent_path();
        }
        if (to_ascii_lower(p.filename().string()) == "vc") {
            p = p.parent_path();
        }
        if (is_directory_noexcept(p)) {
            return p;
        }
    }
    // `<VS>/VC/Tools/MSVC/<ver>/modules/std.ixx` -> walk up 5 levels from `std.ixx`.
    if (!std_ixx.empty()) {
        std::filesystem::path p = std_ixx;
        for (int i = 0; i < 5 && !p.empty(); ++i) {
            p = p.parent_path();
        }
        if (is_directory_noexcept(p)) {
            return p.lexically_normal();
        }
    }
    return {};
}

[[nodiscard]] std::optional<VsEnv> try_active_dev_shell_fast_path() {
    const auto inc = get_nonempty_env("INCLUDE");
    const auto lib = get_nonempty_env("LIB");
    if (!inc || !lib) {
        return std::nullopt;
    }

    const auto cl = find_windows_executable_in_path("cl.exe");
    if (!cl) {
        return std::nullopt;
    }

    const auto cl_dir = cl->parent_path();
    auto link = cl_dir / "link.exe";
    if (!is_regular_file_noexcept(link)) {
        if (auto found = find_windows_executable_in_path("link.exe")) {
            link = std::move(*found);
        }
    }
    auto lib_exe = cl_dir / "lib.exe";
    if (!is_regular_file_noexcept(lib_exe)) {
        if (auto found = find_windows_executable_in_path("lib.exe")) {
            lib_exe = std::move(*found);
        }
    }
    auto pgomgr = cl_dir / "pgomgr.exe";
    if (!is_regular_file_noexcept(pgomgr)) {
        if (auto found = find_windows_executable_in_path("pgomgr.exe")) {
            pgomgr = std::move(*found);
        } else {
            pgomgr.clear();
        }
    }

    const auto std_ixx = locate_std_ixx_from_cl_or_env(*cl);
    if (!std_ixx) {
        return std::nullopt;
    }

    VsEnv env;
    env.cl_exe = cl->lexically_normal();
    env.link_exe = link.lexically_normal();
    env.lib_exe = lib_exe.lexically_normal();
    env.pgomgr_exe = pgomgr.empty() ? std::filesystem::path{} : pgomgr.lexically_normal();
    env.std_ixx = std_ixx->lexically_normal();
    env.msvc_version = infer_msvc_version(env.std_ixx, env.cl_exe);
    env.install_dir = infer_vs_install_dir(env.std_ixx);
    env.arch = std::string(normalize_arch_spec(cl_dir.filename().string()).canonical);
    if (const auto meta = argo::fs::file_meta(env.cl_exe)) {
        env.cl_mtime_ns = meta->mtime_ns;
        env.cl_size = meta->size;
    }
    // Active Developer Shell already provides INCLUDE, LIB, PATH, etc.
    env.env_overrides.clear();
    return env;
}

[[nodiscard]] std::optional<std::filesystem::path> locate_vswhere_exe() {
    if (const auto pf86 = get_nonempty_env("ProgramFiles(x86)")) {
        const auto p = std::filesystem::path(*pf86) / "Microsoft Visual Studio" / "Installer" /
                       "vswhere.exe";
        if (is_regular_file_noexcept(p)) {
            return p;
        }
    }
    const std::filesystem::path default_path(
        R"(C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe)");
    if (is_regular_file_noexcept(default_path)) {
        return default_path;
    }
    return find_windows_executable_in_path("vswhere.exe");
}

[[nodiscard]] std::optional<std::filesystem::path> probe_standard_vs_install_dirs() {
    static constexpr auto kRoots = std::to_array<std::string_view>({
        R"(C:\Program Files\Microsoft Visual Studio\18\Enterprise)",
        R"(C:\Program Files\Microsoft Visual Studio\18\Professional)",
        R"(C:\Program Files\Microsoft Visual Studio\18\Community)",
        R"(C:\Program Files\Microsoft Visual Studio\18\BuildTools)",
        R"(C:\Program Files\Microsoft Visual Studio\18\Preview)",
        R"(C:\Program Files\Microsoft Visual Studio\2022\Enterprise)",
        R"(C:\Program Files\Microsoft Visual Studio\2022\Professional)",
        R"(C:\Program Files\Microsoft Visual Studio\2022\Community)",
        R"(C:\Program Files\Microsoft Visual Studio\2022\BuildTools)",
        R"(C:\Program Files\Microsoft Visual Studio\2022\Preview)",
    });
    for (const auto r : kRoots) {
        const std::filesystem::path p(r);
        if (is_directory_noexcept(p / "VC" / "Tools" / "MSVC")) {
            return p;
        }
    }
    return std::nullopt;
}

struct MsvcToolsetPaths {
    std::string version;
    std::filesystem::path cl_exe;
    std::filesystem::path link_exe;
    std::filesystem::path lib_exe;
    std::filesystem::path pgomgr_exe;
    std::filesystem::path std_ixx;
};

[[nodiscard]] std::expected<MsvcToolsetPaths, std::string>
locate_msvc_toolset_in_install(const std::filesystem::path& install_dir, const ArchSpec& arch) {
    const auto msvc_root = install_dir / "VC" / "Tools" / "MSVC";
    if (!is_directory_noexcept(msvc_root)) {
        return std::unexpected(
            std::format("MSVC toolset directory not found under '{}'", msvc_root.string()));
    }

    std::vector<std::string> candidate_versions;

    // 1. Prefer VS default toolset version file if present.
    const auto default_ver_file =
        install_dir / "VC" / "Auxiliary" / "Build" / "Microsoft.VCToolsVersion.default.txt";
    if (const auto txt = argo::fs::read_text_file(default_ver_file)) {
        const auto trimmed = trim_ascii(*txt);
        if (!trimmed.empty() && is_directory_noexcept(msvc_root / trimmed)) {
            candidate_versions.emplace_back(trimmed);
        }
    }

    // 2. Collect all installed MSVC versions sorted descending.
    std::vector<std::string> discovered_versions;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(msvc_root, ec)) {
        if (ec) {
            break;
        }
        std::error_code dir_ec;
        if (entry.is_directory(dir_ec) && !dir_ec) {
            discovered_versions.push_back(entry.path().filename().string());
        }
    }
    std::ranges::sort(discovered_versions, version_greater);
    for (auto& v : discovered_versions) {
        if (std::ranges::find(candidate_versions, v) == candidate_versions.end()) {
            candidate_versions.push_back(std::move(v));
        }
    }

    for (const auto& ver : candidate_versions) {
        const auto toolset = msvc_root / ver;
        const auto bin_dir = toolset / "bin" / "Hostx64" / std::string(arch.target_bin_dir);
        const auto cl = bin_dir / "cl.exe";
        if (!is_regular_file_noexcept(cl)) {
            continue;
        }
        const auto link = bin_dir / "link.exe";
        const auto lib = bin_dir / "lib.exe";
        const auto pgomgr = bin_dir / "pgomgr.exe";
        const auto std_ixx = toolset / "modules" / "std.ixx";
        return MsvcToolsetPaths{
            ver,
            cl.lexically_normal(),
            link.lexically_normal(),
            lib.lexically_normal(),
            is_regular_file_noexcept(pgomgr) ? pgomgr.lexically_normal() : std::filesystem::path{},
            std_ixx.lexically_normal(),
        };
    }

    return std::unexpected(std::format(
        "no MSVC cl.exe found for arch '{}' under '{}'", arch.canonical, msvc_root.string()));
}

struct VsEnvMemoryCache {
    std::mutex mtx;
    std::map<std::string, VsEnv, std::less<>> entries;
};

[[nodiscard]] VsEnvMemoryCache& vs_env_memory_cache() {
    static VsEnvMemoryCache cache;
    return cache;
}

[[nodiscard]] std::string normalized_path_key(const std::filesystem::path& p) {
    return to_ascii_lower(p.lexically_normal().generic_string());
}

[[nodiscard]] std::vector<std::filesystem::path>
list_vs_env_cache_files_newest_first(const std::filesystem::path& cache_dir) {
    std::vector<std::pair<std::filesystem::file_time_type, std::filesystem::path>> files;
    std::error_code ec;
    if (cache_dir.empty() || !std::filesystem::is_directory(cache_dir, ec) || ec) {
        return {};
    }
    for (const auto& entry : std::filesystem::directory_iterator(cache_dir, ec)) {
        if (ec) {
            break;
        }
        std::error_code f_ec;
        if (!entry.is_regular_file(f_ec) || f_ec) {
            continue;
        }
        const auto& p = entry.path();
        if (to_ascii_lower(p.extension().string()) != ".json") {
            continue;
        }
        std::error_code t_ec;
        const auto mtime = entry.last_write_time(t_ec);
        files.emplace_back(t_ec ? std::filesystem::file_time_type::min() : mtime, p);
    }
    std::ranges::sort(files, [](const auto& a, const auto& b) {
        if (a.first != b.first) {
            return a.first > b.first;
        }
        return a.second.filename().string() > b.second.filename().string();
    });
    std::vector<std::filesystem::path> ordered;
    ordered.reserve(files.size());
    for (auto& [_, path] : files) {
        ordered.push_back(std::move(path));
    }
    return ordered;
}

// Fast-path disk cache lookup executed BEFORE spawning `vswhere.exe`.
// Returns the newest valid snapshot matching `arch_spec` whose `cl_exe` still exists
// with matching `mtime_ns` & `size` AND whose `std_ixx` still exists.
[[nodiscard]] std::optional<VsEnv>
try_load_fast_disk_vs_env(const std::filesystem::path& cache_dir, const ArchSpec& arch_spec) {
    for (const auto& file : list_vs_env_cache_files_newest_first(cache_dir)) {
        auto cached = load_vs_env_cache(file);
        if (!cached) {
            continue;
        }
        if (!cached->env_overrides.contains("INCLUDE") || !cached->env_overrides.contains("LIB")) {
            continue;
        }
        if (!cached->arch.empty()) {
            if (normalize_arch_spec(cached->arch).canonical != arch_spec.canonical) {
                continue;
            }
        } else if (arch_spec.canonical != "amd64") {
            continue;
        }
        if (!is_regular_file_noexcept(cached->cl_exe) ||
            !is_regular_file_noexcept(cached->std_ixx)) {
            continue;
        }
        if (cached->cl_mtime_ns == 0 && cached->cl_size == 0) {
            continue;
        }
        const auto cl_meta = argo::fs::file_meta(cached->cl_exe);
        if (!cl_meta || cl_meta->mtime_ns != cached->cl_mtime_ns ||
            cl_meta->size != cached->cl_size) {
            continue;
        }
        return cached;
    }
    return std::nullopt;
}

// Looks up a persisted `supports_cpp23preview` flag matching `(cl_exe, mtime_ns, size)`
// in `cache_dir` (used when running inside an active VS Developer Shell so `cl.exe /Zs`
// is still skipped on steady-state invocations).
[[nodiscard]] std::optional<bool>
find_persisted_cpp23preview(const std::filesystem::path& cache_dir,
                            const std::filesystem::path& cl_exe, std::int64_t cl_mtime_ns,
                            std::uintmax_t cl_size) {
    if (cache_dir.empty() || cl_exe.empty() || (cl_mtime_ns == 0 && cl_size == 0)) {
        return std::nullopt;
    }
    const std::string want_cl = normalized_path_key(cl_exe);
    for (const auto& file : list_vs_env_cache_files_newest_first(cache_dir)) {
        const auto cached = load_vs_env_cache(file);
        if (!cached || !cached->supports_cpp23preview.has_value()) {
            continue;
        }
        if (normalized_path_key(cached->cl_exe) == want_cl &&
            cached->cl_mtime_ns == cl_mtime_ns && cached->cl_size == cl_size) {
            return cached->supports_cpp23preview;
        }
    }
    return std::nullopt;
}

} // namespace

std::filesystem::path resolve_vs_env_cache_root() {
    if (const auto env_cache = get_nonempty_env("ARGO_CACHE_DIR")) {
        const std::string low = to_ascii_lower(trim_ascii(*env_cache));
        if (low == "off" || low == "none" || low == "0") {
            return {};
        }
        return std::filesystem::path(*env_cache) / "vs_env";
    }
#ifdef _WIN32
    if (const auto local_app_data = get_nonempty_env("LOCALAPPDATA")) {
        return std::filesystem::path(*local_app_data) / "argo" / "cache" / "vs_env";
    }
    if (const auto userprofile = get_nonempty_env("USERPROFILE")) {
        return std::filesystem::path(*userprofile) / ".argo" / "cache" / "vs_env";
    }
#else
    if (const auto xdg = get_nonempty_env("XDG_CACHE_HOME")) {
        return std::filesystem::path(*xdg) / "argo" / "vs_env";
    }
    if (const auto home = get_nonempty_env("HOME")) {
        return std::filesystem::path(*home) / ".cache" / "argo" / "vs_env";
    }
#endif
    std::error_code ec;
    const auto tmp = std::filesystem::temp_directory_path(ec);
    if (ec || tmp.empty()) {
        return {};
    }
    return tmp / "argo-cache" / "vs_env";
}

std::string compute_vs_env_cache_key(const std::filesystem::path& install_dir,
                                     std::string_view msvc_version, std::string_view arch,
                                     std::optional<argo::fs::FileMeta> cl_meta) {
    const std::string norm_install = to_ascii_lower(install_dir.lexically_normal().generic_string());
    const std::string payload = std::format(
        "vs-env-v1|{}|{}|{}|{}|{}", norm_install, msvc_version, normalize_arch_spec(arch).canonical,
        cl_meta ? cl_meta->mtime_ns : std::int64_t{0}, cl_meta ? cl_meta->size : std::uintmax_t{0});
    return argo::sha256::sha256_hex(payload).substr(0, 16);
}

std::expected<std::filesystem::path, std::string>
parse_vswhere_install_path(std::string_view json_text) {
    // Strip optional UTF-8 BOM.
    if (json_text.size() >= 3 && static_cast<unsigned char>(json_text[0]) == 0xEF &&
        static_cast<unsigned char>(json_text[1]) == 0xBB &&
        static_cast<unsigned char>(json_text[2]) == 0xBF) {
        json_text.remove_prefix(3);
    }

    auto parsed = argo::json::parse_json(json_text);
    if (!parsed) {
        return std::unexpected(std::format("failed to parse vswhere JSON: {}", parsed.error()));
    }
    const auto* arr = parsed->as_array();
    if (arr == nullptr) {
        return std::unexpected("vswhere JSON output is not an array");
    }
    if (arr->empty()) {
        return std::unexpected("vswhere reported no Visual Studio installations with VC tools");
    }

    for (const auto& entry : *arr) {
        if (!entry.is_object()) {
            continue;
        }
        if (const auto* p = entry.find("installationPath");
            p != nullptr && p->as_string() != nullptr && !p->as_string()->empty()) {
            return std::filesystem::path(*p->as_string());
        }
        if (const auto* p = entry.find("resolvedInstallationPath");
            p != nullptr && p->as_string() != nullptr && !p->as_string()->empty()) {
            return std::filesystem::path(*p->as_string());
        }
    }
    return std::unexpected("vswhere JSON entries missing 'installationPath'");
}

std::map<std::string, std::string> parse_windows_set_output(std::string_view set_stdout) {
    std::map<std::string, std::string> result;
    std::size_t pos = 0;
    while (pos <= set_stdout.size()) {
        const auto nl = set_stdout.find('\n', pos);
        std::string_view line = (nl == std::string_view::npos) ? set_stdout.substr(pos)
                                                               : set_stdout.substr(pos, nl - pos);
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        if (!line.empty() && line.front() != '=') {
            if (const auto eq = line.find('='); eq != std::string_view::npos && eq > 0) {
                const auto raw_key = line.substr(0, eq);
                const auto raw_val = line.substr(eq + 1);
                if (const auto canon = canonical_vs_env_key(raw_key); canon && !raw_val.empty()) {
                    result.insert_or_assign(std::string(*canon), std::string(raw_val));
                }
            }
        }
        if (nl == std::string_view::npos) {
            break;
        }
        pos = nl + 1;
    }
    return result;
}

std::optional<VsEnv> load_vs_env_cache(const std::filesystem::path& cache_file) {
    const auto text = argo::fs::read_text_file(cache_file);
    if (!text) {
        return std::nullopt;
    }
    const auto parsed = argo::json::parse_json(*text);
    if (!parsed || !parsed->is_object()) {
        return std::nullopt;
    }
    const auto* ver = parsed->find("version");
    if (ver == nullptr || !ver->is_int() || *ver->as_int() != 1) {
        return std::nullopt;
    }

    auto read_str = [&](std::string_view key) -> std::optional<std::string> {
        const auto* v = parsed->find(key);
        if (v == nullptr || v->as_string() == nullptr) {
            return std::nullopt;
        }
        return *v->as_string();
    };

    const auto cl = read_str("cl_exe");
    const auto link = read_str("link_exe");
    const auto lib = read_str("lib_exe");
    const auto std_ixx = read_str("std_ixx");
    const auto install_dir = read_str("install_dir");
    const auto msvc_ver = read_str("msvc_version");
    if (!cl || cl->empty() || !link || !lib || !std_ixx || !install_dir || !msvc_ver) {
        return std::nullopt;
    }

    VsEnv env;
    env.cl_exe = *cl;
    env.link_exe = *link;
    env.lib_exe = *lib;
    env.std_ixx = *std_ixx;
    env.install_dir = *install_dir;
    env.msvc_version = *msvc_ver;

    if (const auto pgomgr = read_str("pgomgr_exe"); pgomgr && !pgomgr->empty()) {
        env.pgomgr_exe = *pgomgr;
    } else if (!env.cl_exe.empty()) {
        const auto sibling = env.cl_exe.parent_path() / "pgomgr.exe";
        if (is_regular_file_noexcept(sibling)) {
            env.pgomgr_exe = sibling.lexically_normal();
        }
    }
    if (const auto* preview_v = parsed->find("supports_cpp23preview")) {
        if (const auto* b = preview_v->as_bool()) {
            env.supports_cpp23preview = *b;
        }
    }
    if (const auto arch = read_str("arch"); arch && !arch->empty()) {
        env.arch = *arch;
    }
    if (const auto* mtime_v = parsed->find("cl_mtime_ns")) {
        if (const auto* iv = mtime_v->as_int()) {
            env.cl_mtime_ns = *iv;
        }
    }
    if (const auto* size_v = parsed->find("cl_size")) {
        if (const auto* iv = size_v->as_int(); iv != nullptr && *iv >= 0) {
            env.cl_size = static_cast<std::uintmax_t>(*iv);
        }
    }

    if (const auto* overrides_v = parsed->find("env_overrides")) {
        const auto* obj = overrides_v->as_object();
        if (obj == nullptr) {
            return std::nullopt;
        }
        for (const auto& [k, v] : *obj) {
            if (const auto* s = v.as_string()) {
                env.env_overrides.insert_or_assign(k, *s);
            }
        }
    }
    return env;
}

std::expected<void, std::string> save_vs_env_cache(const std::filesystem::path& cache_file,
                                                   const VsEnv& env) {
    if (const auto parent = cache_file.parent_path(); !parent.empty()) {
        if (auto mk = argo::fs::create_directories(parent); !mk) {
            return std::unexpected(mk.error());
        }
    }

    std::int64_t cl_mtime_ns = env.cl_mtime_ns;
    std::uintmax_t cl_size = env.cl_size;
    if (cl_mtime_ns == 0 && cl_size == 0 && is_regular_file_noexcept(env.cl_exe)) {
        if (const auto meta = argo::fs::file_meta(env.cl_exe)) {
            cl_mtime_ns = meta->mtime_ns;
            cl_size = meta->size;
        }
    }

    argo::json::JsonValue::Object overrides_obj;
    for (const auto& [k, v] : env.env_overrides) {
        overrides_obj.insert_or_assign(k, argo::json::JsonValue{v});
    }

    argo::json::JsonValue::Object root;
    root.insert_or_assign("version", argo::json::JsonValue{1});
    root.insert_or_assign("cl_exe", argo::json::JsonValue{env.cl_exe.string()});
    root.insert_or_assign("link_exe", argo::json::JsonValue{env.link_exe.string()});
    root.insert_or_assign("lib_exe", argo::json::JsonValue{env.lib_exe.string()});
    root.insert_or_assign("std_ixx", argo::json::JsonValue{env.std_ixx.string()});
    root.insert_or_assign("install_dir", argo::json::JsonValue{env.install_dir.string()});
    root.insert_or_assign("msvc_version", argo::json::JsonValue{env.msvc_version});
    if (!env.pgomgr_exe.empty()) {
        root.insert_or_assign("pgomgr_exe", argo::json::JsonValue{env.pgomgr_exe.string()});
    }
    if (env.supports_cpp23preview.has_value()) {
        root.insert_or_assign("supports_cpp23preview",
                              argo::json::JsonValue{*env.supports_cpp23preview});
    }
    if (!env.arch.empty()) {
        root.insert_or_assign("arch", argo::json::JsonValue{env.arch});
    }
    if (cl_mtime_ns != 0 || cl_size != 0) {
        root.insert_or_assign("cl_mtime_ns", argo::json::JsonValue{cl_mtime_ns});
        root.insert_or_assign("cl_size",
                              argo::json::JsonValue{static_cast<std::int64_t>(cl_size)});
    }
    root.insert_or_assign("env_overrides", argo::json::JsonValue{std::move(overrides_obj)});

    const std::string json = argo::json::serialize_json(argo::json::JsonValue{std::move(root)},
                                                        /*pretty=*/true);
    return argo::fs::write_text_file_atomic(cache_file, json);
}

void persist_vs_env_cpp23preview(const VsEnv& env, bool supported,
                                 const std::filesystem::path& cache_dir_override) {
    const std::string want_cl = normalized_path_key(env.cl_exe);
    std::int64_t cl_mtime_ns = env.cl_mtime_ns;
    std::uintmax_t cl_size = env.cl_size;
    if (cl_mtime_ns == 0 && cl_size == 0 && is_regular_file_noexcept(env.cl_exe)) {
        if (const auto meta = argo::fs::file_meta(env.cl_exe)) {
            cl_mtime_ns = meta->mtime_ns;
            cl_size = meta->size;
        }
    }

    {
        auto& cache = vs_env_memory_cache();
        std::scoped_lock lock(cache.mtx);
        for (auto& [_, entry] : cache.entries) {
            if (normalized_path_key(entry.cl_exe) == want_cl &&
                (cl_mtime_ns == 0 || entry.cl_mtime_ns == 0 || entry.cl_mtime_ns == cl_mtime_ns)) {
                entry.supports_cpp23preview = supported;
            }
        }
    }

    const std::filesystem::path cache_root =
        cache_dir_override.empty() ? resolve_vs_env_cache_root() : cache_dir_override;
    if (cache_root.empty() || env.install_dir.empty() || env.msvc_version.empty()) {
        return;
    }

    const std::string eff_arch =
        env.arch.empty() ? std::string("amd64")
                         : std::string(normalize_arch_spec(env.arch).canonical);
    std::optional<argo::fs::FileMeta> cl_meta;
    if (cl_mtime_ns != 0 || cl_size != 0) {
        cl_meta = argo::fs::FileMeta{cl_mtime_ns, cl_size};
    }
    const std::string key =
        compute_vs_env_cache_key(env.install_dir, env.msvc_version, eff_arch, cl_meta);
    const auto cache_file = cache_root / (key + ".json");

    if (auto existing = load_vs_env_cache(cache_file)) {
        existing->supports_cpp23preview = supported;
        if (existing->arch.empty()) {
            existing->arch = eff_arch;
        }
        if (existing->cl_mtime_ns == 0 && existing->cl_size == 0) {
            existing->cl_mtime_ns = cl_mtime_ns;
            existing->cl_size = cl_size;
        }
        if (existing->pgomgr_exe.empty() && !env.pgomgr_exe.empty()) {
            existing->pgomgr_exe = env.pgomgr_exe;
        }
        (void)save_vs_env_cache(cache_file, *existing);
        return;
    }

    VsEnv updated = env;
    updated.supports_cpp23preview = supported;
    updated.arch = eff_arch;
    updated.cl_mtime_ns = cl_mtime_ns;
    updated.cl_size = cl_size;
    (void)save_vs_env_cache(cache_file, updated);
}

void clear_vs_env_memory_cache() {
    auto& cache = vs_env_memory_cache();
    std::scoped_lock lock(cache.mtx);
    cache.entries.clear();
}

std::optional<std::filesystem::path>
find_windows_executable_in_path(std::string_view exe_name, std::string_view path_env_override) {
    if (exe_name.empty()) {
        return std::nullopt;
    }

    std::string path_storage;
    std::string_view path_view = path_env_override;
    if (path_view.empty()) {
        if (const auto env_path = get_nonempty_env("PATH")) {
            path_storage = *env_path;
            path_view = path_storage;
        } else {
            return std::nullopt;
        }
    }

#ifdef _WIN32
    constexpr char kPathSep = ';';
#else
    constexpr char kPathSep = ':';
#endif

    const std::string target_name = ensure_exe_suffix(exe_name);
    std::string_view rem = path_view;
    while (true) {
        const auto sep = rem.find(kPathSep);
        auto dir = trim_ascii(sep == std::string_view::npos ? rem : rem.substr(0, sep));
        if (dir.size() >= 2 && dir.front() == '"' && dir.back() == '"') {
            dir = dir.substr(1, dir.size() - 2);
        }
        if (!dir.empty()) {
            const auto candidate = std::filesystem::path(dir) / target_name;
            if (is_regular_file_noexcept(candidate)) {
                return candidate.lexically_normal();
            }
            if (target_name != exe_name) {
                const auto raw_cand = std::filesystem::path(dir) / exe_name;
                if (is_regular_file_noexcept(raw_cand)) {
                    return raw_cand.lexically_normal();
                }
            }
        }
        if (sep == std::string_view::npos) {
            break;
        }
        rem.remove_prefix(sep + 1);
    }
    return std::nullopt;
}

std::optional<std::filesystem::path>
discover_windows_llvm_tool(std::string_view tool_name, const std::filesystem::path& vs_install_dir) {
    if (tool_name.empty()) {
        return std::nullopt;
    }
    const std::string exe = ensure_exe_suffix(tool_name);

    // 1. Active PATH
    if (auto found = find_windows_executable_in_path(exe)) {
        return found;
    }

    // 2. Provided Visual Studio installation's bundled LLVM
    if (!vs_install_dir.empty()) {
        const std::array<std::filesystem::path, 3> vs_llvm_dirs = {
            vs_install_dir / "VC" / "Tools" / "Llvm" / "x64" / "bin",
            vs_install_dir / "VC" / "Tools" / "Llvm" / "ARM64" / "bin",
            vs_install_dir / "VC" / "Tools" / "Llvm" / "bin",
        };
        for (const auto& dir : vs_llvm_dirs) {
            const auto cand = dir / exe;
            if (is_regular_file_noexcept(cand)) {
                return cand.lexically_normal();
            }
        }
    }

    // 3. Well-known Visual Studio bundled LLVM locations (when `vs_install_dir` omitted)
    if (const auto vs_root = probe_standard_vs_install_dirs()) {
        const auto cand = *vs_root / "VC" / "Tools" / "Llvm" / "x64" / "bin" / exe;
        if (is_regular_file_noexcept(cand)) {
            return cand.lexically_normal();
        }
    }

    // 4. Standalone LLVM for Windows installers
    static constexpr auto kStandaloneLlvmDirs = std::to_array<std::string_view>({
        R"(C:\Program Files\LLVM\bin)",
        R"(C:\Program Files (x86)\LLVM\bin)",
    });
    for (const auto dir : kStandaloneLlvmDirs) {
        const auto cand = std::filesystem::path(dir) / exe;
        if (is_regular_file_noexcept(cand)) {
            return cand.lexically_normal();
        }
    }
    return std::nullopt;
}

WindowsLlvmTools discover_windows_llvm_tools(const std::filesystem::path& vs_install_dir) {
    auto find_or_empty = [&](std::string_view name) -> std::filesystem::path {
        if (auto p = discover_windows_llvm_tool(name, vs_install_dir)) {
            return std::move(*p);
        }
        return {};
    };
    return WindowsLlvmTools{
        .clangxx_exe = find_or_empty("clang++"),
        .clang_exe = find_or_empty("clang"),
        .clang_cl_exe = find_or_empty("clang-cl"),
        .clang_scan_deps_exe = find_or_empty("clang-scan-deps"),
        .lld_link_exe = find_or_empty("lld-link"),
        .llvm_lib_exe = find_or_empty("llvm-lib"),
        .llvm_ar_exe = find_or_empty("llvm-ar"),
        .llvm_profdata_exe = find_or_empty("llvm-profdata"),
    };
}

std::string msvc_asan_runtime_lib_name(std::string_view arch) {
    const ArchSpec spec = normalize_arch_spec(arch);
    return std::format("clang_rt.asan_dynamic_runtime_thunk-{}.lib", msvc_asan_arch_suffix(spec));
}

std::optional<std::filesystem::path>
find_msvc_asan_runtime_in_dirs(std::span<const std::filesystem::path> lib_dirs,
                               std::string_view arch) {
    const ArchSpec spec = normalize_arch_spec(arch);
    const std::string_view suffix = msvc_asan_arch_suffix(spec);
    const std::array<std::string, 2> candidates = {
        std::format("clang_rt.asan_dynamic_runtime_thunk-{}.lib", suffix),
        std::format("clang_rt.asan_dynamic-{}.lib", suffix),
    };
    for (const auto& dir : lib_dirs) {
        if (dir.empty()) {
            continue;
        }
        for (const auto& fname : candidates) {
            const auto cand = dir / fname;
            if (is_regular_file_noexcept(cand)) {
                return cand.lexically_normal();
            }
        }
    }
    return std::nullopt;
}

std::optional<std::filesystem::path> find_msvc_asan_runtime(const VsEnv& vs) {
    std::string_view arch_sv = vs.arch;
    std::string inferred_arch;
    if (arch_sv.empty() && !vs.cl_exe.empty()) {
        inferred_arch = vs.cl_exe.parent_path().filename().string();
        arch_sv = inferred_arch;
    }
    const ArchSpec arch_spec = normalize_arch_spec(arch_sv);

    std::vector<std::filesystem::path> dirs;
    std::set<std::string, std::less<>> seen;
    auto add_dir = [&](const std::filesystem::path& p) {
        if (p.empty()) {
            return;
        }
        const auto norm = p.lexically_normal();
        if (seen.insert(normalized_path_key(norm)).second) {
            dirs.push_back(norm);
        }
    };

    // 1. `<vs.cl_exe>/../../../../lib/<arch>` -> `VC\Tools\MSVC\<ver>\lib\x64`
    if (!vs.cl_exe.empty()) {
        std::filesystem::path toolset = vs.cl_exe;
        bool walked = true;
        for (int i = 0; i < 4; ++i) {
            const auto next = toolset.parent_path();
            if (next.empty() || next == toolset) {
                walked = false;
                break;
            }
            toolset = next;
        }
        if (walked) {
            add_dir(toolset / "lib" / std::string(arch_spec.target_bin_dir));
        }
    }

    // 2. Fallback from `(install_dir, msvc_version)` when `cl_exe` layout is non-standard
    if (!vs.install_dir.empty() && !vs.msvc_version.empty()) {
        add_dir(vs.install_dir / "VC" / "Tools" / "MSVC" / vs.msvc_version / "lib" /
                std::string(arch_spec.target_bin_dir));
    }

    // 3. `;`-delimited entries in `vs.env_overrides["LIB"]` (or process `LIB` if active Dev Shell)
    auto append_lib_env = [&](std::string_view lib_env) {
        std::string_view rem = lib_env;
        while (true) {
            const auto sep = rem.find(';');
            auto entry = trim_ascii(sep == std::string_view::npos ? rem : rem.substr(0, sep));
            if (entry.size() >= 2 && entry.front() == '"' && entry.back() == '"') {
                entry = entry.substr(1, entry.size() - 2);
            }
            if (!entry.empty()) {
                add_dir(std::filesystem::path(entry));
            }
            if (sep == std::string_view::npos) {
                break;
            }
            rem.remove_prefix(sep + 1);
        }
    };

    if (const auto it = vs.env_overrides.find("LIB"); it != vs.env_overrides.end()) {
        append_lib_env(it->second);
    } else if (vs.env_overrides.empty()) {
        if (const auto proc_lib = get_nonempty_env("LIB")) {
            append_lib_env(*proc_lib);
        }
    }

    return find_msvc_asan_runtime_in_dirs(dirs, arch_spec.canonical);
}

std::expected<VsEnv, std::string> discover_vs_env(argo::process::ProcessRunner& runner,
                                                  std::string_view arch) {
    return discover_vs_env(runner, resolve_vs_env_cache_root(), arch, /*allow_fast_path=*/true);
}

std::expected<VsEnv, std::string>
discover_vs_env(argo::process::ProcessRunner& runner,
                const std::filesystem::path& cache_dir_override, std::string_view arch,
                bool allow_fast_path) {
    const ArchSpec arch_spec = normalize_arch_spec(arch);

    // 1. Fast path: already inside a Visual Studio Developer Shell.
    if (allow_fast_path) {
        if (auto active = try_active_dev_shell_fast_path()) {
            if (!cache_dir_override.empty() && !active->supports_cpp23preview.has_value()) {
                active->supports_cpp23preview = find_persisted_cpp23preview(
                    cache_dir_override, active->cl_exe, active->cl_mtime_ns, active->cl_size);
            }
            return *active;
        }
    }

    // 2. Check in-process memory cache (keyed by arch + cache_dir + allow_fast_path).
    const std::string mem_key =
        std::format("{}|{}|{}", arch_spec.canonical, cache_dir_override.string(),
                    allow_fast_path ? 1 : 0);
    {
        auto& cache = vs_env_memory_cache();
        std::scoped_lock lock(cache.mtx);
        if (const auto it = cache.entries.find(mem_key); it != cache.entries.end()) {
            return it->second;
        }
    }

    // 3. Fast-path disk cache check BEFORE spawning `vswhere.exe` (0 subprocesses!).
    if (!cache_dir_override.empty()) {
        if (auto cached = try_load_fast_disk_vs_env(cache_dir_override, arch_spec)) {
            auto& cache = vs_env_memory_cache();
            std::scoped_lock lock(cache.mtx);
            cache.entries.insert_or_assign(mem_key, *cached);
            return *cached;
        }
    }

    // 4. Locate Visual Studio installation via `vswhere.exe` (with standard-path fallback).
    std::filesystem::path install_dir;
    if (const auto vswhere = locate_vswhere_exe()) {
        argo::process::CommandSpec spec;
        spec.args = {
            vswhere->string(),
            "-latest",
            "-products",
            "*",
            "-requires",
            "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
            "-format",
            "json",
        };
        spec.capture_stderr_separately = true;
        if (const auto res = runner.run(spec); res && res->exit_code == 0) {
            const std::string_view json_view =
                res->stdout_output.empty() ? std::string_view(res->output)
                                           : std::string_view(res->stdout_output);
            if (auto parsed = parse_vswhere_install_path(json_view)) {
                install_dir = std::move(*parsed);
            }
        }
    }
    if (install_dir.empty()) {
        if (auto fallback = probe_standard_vs_install_dirs()) {
            install_dir = std::move(*fallback);
        }
    }
    if (install_dir.empty()) {
        return std::unexpected(
            "could not locate Visual Studio / Build Tools with C++ VC tools "
            "(install Visual Studio 'Desktop development with C++' or launch from a "
            "Developer Command Prompt)");
    }

    // 4. Locate MSVC toolset (`cl.exe`, `link.exe`, `lib.exe`, `std.ixx`).
    auto toolset = locate_msvc_toolset_in_install(install_dir, arch_spec);
    if (!toolset) {
        return std::unexpected(toolset.error());
    }

    // 5. Check exact disk snapshot cache by key (also upgrades legacy v1 snapshots
    //    missing `cl_mtime_ns`/`cl_size` and preserves any prior `supports_cpp23preview`).
    std::filesystem::path cache_file;
    const auto cl_meta = argo::fs::file_meta(toolset->cl_exe);
    std::optional<bool> prior_cpp23preview;
    if (!cache_dir_override.empty()) {
        const std::string key =
            compute_vs_env_cache_key(install_dir, toolset->version, arch_spec.canonical, cl_meta);
        cache_file = cache_dir_override / (key + ".json");
        if (auto cached = load_vs_env_cache(cache_file)) {
            prior_cpp23preview = cached->supports_cpp23preview;
            if (is_regular_file_noexcept(cached->cl_exe) &&
                is_regular_file_noexcept(cached->std_ixx) &&
                cached->env_overrides.contains("INCLUDE") &&
                cached->env_overrides.contains("LIB")) {
                const bool needs_upgrade = (cached->cl_mtime_ns == 0 && cached->cl_size == 0) ||
                                           cached->arch.empty() ||
                                           (cached->pgomgr_exe.empty() && !toolset->pgomgr_exe.empty());
                if (needs_upgrade) {
                    cached->arch = std::string(arch_spec.canonical);
                    if (cl_meta) {
                        cached->cl_mtime_ns = cl_meta->mtime_ns;
                        cached->cl_size = cl_meta->size;
                    }
                    if (cached->pgomgr_exe.empty()) {
                        cached->pgomgr_exe = toolset->pgomgr_exe;
                    }
                    (void)save_vs_env_cache(cache_file, *cached);
                }
                auto& cache = vs_env_memory_cache();
                std::scoped_lock lock(cache.mtx);
                cache.entries.insert_or_assign(mem_key, *cached);
                return *cached;
            }
        }
    }

    // 6. Cold cache: invoke `vcvarsall.bat` (fallback `VsDevCmd.bat`) ONCE via cmd.exe.
    const auto vcvarsall = install_dir / "VC" / "Auxiliary" / "Build" / "vcvarsall.bat";
    const auto vsdevcmd = install_dir / "Common7" / "Tools" / "VsDevCmd.bat";
    argo::process::CommandSpec env_spec;
    env_spec.capture_stderr_separately = true;

    if (is_regular_file_noexcept(vcvarsall)) {
        env_spec.args = {
            "cmd.exe",
            "/d",
            "/c",
            "call",
            vcvarsall.string(),
            std::string(arch_spec.vcvars_arg),
            ">NUL",
            "2>&1",
            "&&",
            "set",
        };
    } else if (is_regular_file_noexcept(vsdevcmd)) {
        env_spec.args = {
            "cmd.exe",
            "/d",
            "/c",
            "call",
            vsdevcmd.string(),
            std::format("-arch={}", arch_spec.vsdevcmd_arch),
            "-host_arch=amd64",
            ">NUL",
            "2>&1",
            "&&",
            "set",
        };
    } else {
        return std::unexpected(std::format(
            "found Visual Studio at '{}' but neither vcvarsall.bat nor VsDevCmd.bat exists",
            install_dir.string()));
    }

    const auto env_res = runner.run(env_spec);
    if (!env_res) {
        return std::unexpected(std::format(
            "failed to invoke Visual Studio environment script: {}", env_res.error()));
    }
    if (env_res->exit_code != 0) {
        return std::unexpected(std::format(
            "Visual Studio environment script failed with exit code {}", env_res->exit_code));
    }

    const std::string_view out_view = env_res->stdout_output.empty()
                                          ? std::string_view(env_res->output)
                                          : std::string_view(env_res->stdout_output);
    auto overrides = parse_windows_set_output(out_view);
    if (!overrides.contains("INCLUDE") || !overrides.contains("LIB")) {
        return std::unexpected(
            "Visual Studio environment capture did not populate INCLUDE and LIB "
            "(ensure Windows SDK and MSVC C++ toolset are installed)");
    }

    VsEnv env;
    env.cl_exe = std::move(toolset->cl_exe);
    env.link_exe = std::move(toolset->link_exe);
    env.lib_exe = std::move(toolset->lib_exe);
    env.pgomgr_exe = std::move(toolset->pgomgr_exe);
    env.std_ixx = std::move(toolset->std_ixx);
    env.install_dir = install_dir.lexically_normal();
    env.msvc_version = std::move(toolset->version);
    env.env_overrides = std::move(overrides);
    env.supports_cpp23preview = prior_cpp23preview;
    env.arch = std::string(arch_spec.canonical);
    if (cl_meta) {
        env.cl_mtime_ns = cl_meta->mtime_ns;
        env.cl_size = cl_meta->size;
    }

    if (!cache_file.empty()) {
        // Best-effort atomic snapshot write (never fail builds if cache dir is read-only).
        (void)save_vs_env_cache(cache_file, env);
    }

    {
        auto& cache = vs_env_memory_cache();
        std::scoped_lock lock(cache.mtx);
        cache.entries.insert_or_assign(mem_key, env);
    }
    return env;
}

} // namespace argo::toolchain
