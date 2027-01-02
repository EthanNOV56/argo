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

    const auto std_ixx = locate_std_ixx_from_cl_or_env(*cl);
    if (!std_ixx) {
        return std::nullopt;
    }

    VsEnv env;
    env.cl_exe = cl->lexically_normal();
    env.link_exe = link.lexically_normal();
    env.lib_exe = lib_exe.lexically_normal();
    env.std_ixx = std_ixx->lexically_normal();
    env.msvc_version = infer_msvc_version(env.std_ixx, env.cl_exe);
    env.install_dir = infer_vs_install_dir(env.std_ixx);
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
        const auto std_ixx = toolset / "modules" / "std.ixx";
        return MsvcToolsetPaths{
            ver,
            cl.lexically_normal(),
            link.lexically_normal(),
            lib.lexically_normal(),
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
    root.insert_or_assign("env_overrides", argo::json::JsonValue{std::move(overrides_obj)});

    const std::string json = argo::json::serialize_json(argo::json::JsonValue{std::move(root)},
                                                        /*pretty=*/true);
    return argo::fs::write_text_file_atomic(cache_file, json);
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

    // 3. Locate Visual Studio installation via `vswhere.exe` (with standard-path fallback).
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

    // 5. Check disk snapshot cache (unless disabled via empty `cache_dir_override`).
    std::filesystem::path cache_file;
    if (!cache_dir_override.empty()) {
        const auto cl_meta = argo::fs::file_meta(toolset->cl_exe);
        const std::string key =
            compute_vs_env_cache_key(install_dir, toolset->version, arch_spec.canonical, cl_meta);
        cache_file = cache_dir_override / (key + ".json");
        if (auto cached = load_vs_env_cache(cache_file)) {
            if (is_regular_file_noexcept(cached->cl_exe) &&
                cached->env_overrides.contains("INCLUDE") &&
                cached->env_overrides.contains("LIB")) {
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
    env.std_ixx = std::move(toolset->std_ixx);
    env.install_dir = install_dir.lexically_normal();
    env.msvc_version = std::move(toolset->version);
    env.env_overrides = std::move(overrides);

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
