export module argo.scan_deps;

import std;
import argo.fs;
import argo.json;
import argo.process;
import argo.scanner;
import argo.toolchain.vs_env;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.scan_deps`)
// P1689R5 JSON parser, `clang-scan-deps` & MSVC `cl /scanDependencies`
// adapters, and dual-engine C++23 module dependency scanner
// (`auto` / `fast` / `clang-scan-deps`).
// ---------------------------------------------------------------------------

export namespace argo::scanner {

enum class ScannerMode {
    Auto,
    Fast,
    ClangScanDeps,
};

struct DualScanResult {
    ModuleDeps deps;
    bool used_p1689 = false;
    std::optional<std::string> warning = std::nullopt;
};

// Parses `"auto"`, `"fast"`, or `"clang-scan-deps"` into `ScannerMode`.
[[nodiscard]] std::expected<ScannerMode, std::string> parse_scanner_mode(std::string_view text);

// Locates `clang-scan-deps` on `PATH` (and VS LLVM / `C:\Program Files\LLVM\bin` on Windows).
[[nodiscard]] std::expected<std::string, std::string> discover_clang_scan_deps();

// Probes `clang-scan-deps-21`, `clang-scan-deps`, and (on Windows) discovered LLVM paths
// via `runner` (`--version`). Cached in-process keyed by effective `PATH` + `VSINSTALLDIR`.
[[nodiscard]] std::expected<std::string, std::string>
discover_clang_scan_deps(argo::process::ProcessRunner& runner);

// Clears the in-process `discover_clang_scan_deps` discovery cache (for unit tests).
void clear_scan_deps_cache();

// Parses a P1689R5 JSON document emitted by `clang-scan-deps -format=p1689` or
// MSVC `cl /scanDependencies` into `ModuleDeps` (supporting primary interfaces,
// interface/internal partitions, and module requirements).
[[nodiscard]] std::expected<ModuleDeps, std::string> parse_p1689_json(std::string_view json_text);

// Invokes `clang-scan-deps -format=p1689` on `file` and parses the resulting
// P1689R5 JSON payload. Supports Linux/macOS libc++ Clang, Windows MSVC-ABI
// Clang (`clang++.exe`), and `clang-cl.exe`.
[[nodiscard]] std::expected<ModuleDeps, std::string>
scan_file_p1689(const std::filesystem::path& file, std::string_view compiler,
                std::span<const std::string> extra_compile_flags, std::string_view scan_deps_bin,
                argo::process::ProcessRunner& runner, std::string_view cxx_standard = "c++23",
                std::string_view stdlib_name = "",
                const std::map<std::string, std::string>& env_overrides = {});

// Invokes MSVC `cl.exe /nologo /TP /std:... /scanDependencies <tmp.json> /c /FoNUL <file>`
// and parses the resulting P1689R5 JSON via `parse_p1689_json`.
[[nodiscard]] std::expected<ModuleDeps, std::string>
scan_file_p1689_msvc(const std::filesystem::path& file, std::string_view cl_exe,
                     std::span<const std::string> extra_compile_flags,
                     argo::process::ProcessRunner& runner, std::string_view cxx_standard = "c++23",
                     const std::map<std::string, std::string>& env_overrides = {},
                     bool supports_cpp23preview = true);

// Dual-engine module scanner per Spec §2.6:
// - `Fast`: always uses built-in `scan_module_deps`.
// - `ClangScanDeps`: always delegates to P1689R5 (`cl /scanDependencies` for MSVC,
//   `clang-scan-deps` for Clang/clang-cl).
// - `Auto`: uses built-in scanner; delegates to P1689R5 iff
//   `has_conditional_import == true` and a P1689R5 scanner is available
//   (otherwise falls back to fast scan with a diagnostic warning).
[[nodiscard]] std::expected<DualScanResult, std::string>
scan_file_dual_engine(const std::filesystem::path& file, std::string_view source_text,
                      ScannerMode mode, std::string_view compiler,
                      std::span<const std::string> extra_compile_flags,
                      std::string_view scan_deps_bin, argo::process::ProcessRunner& runner,
                      std::string_view cxx_standard = "c++23", std::string_view stdlib_name = "",
                      const std::map<std::string, std::string>& env_overrides = {},
                      bool is_msvc_cl = false);

} // namespace argo::scanner

// ---------------------------------------------------------------------------
// Implementations
// ---------------------------------------------------------------------------

namespace argo::scanner {

namespace {

[[nodiscard]] std::string to_ascii_lower(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (const char c : sv) {
        out.push_back((c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c);
    }
    return out;
}

[[nodiscard]] std::string compiler_basename_lower(std::string_view compiler) {
    const auto sep = compiler.find_last_of("/\\");
    const auto base = (sep == std::string_view::npos) ? compiler : compiler.substr(sep + 1);
    return to_ascii_lower(base);
}

[[nodiscard]] bool is_msvc_cl_compiler(std::string_view compiler) {
    const std::string base = compiler_basename_lower(compiler);
    return base == "cl" || base == "cl.exe";
}

[[nodiscard]] bool is_clang_cl_compiler(std::string_view compiler) {
    const std::string base = compiler_basename_lower(compiler);
    return base == "clang-cl" || base == "clang-cl.exe" || base.starts_with("clang-cl-");
}

[[nodiscard]] std::string msvc_scan_std_flag(std::string_view cxx_standard,
                                             bool supports_cpp23preview = true) {
    if (cxx_standard.empty() || cxx_standard == "c++23" || cxx_standard == "gnu++23" ||
        cxx_standard == "c++2b" || cxx_standard == "gnu++2b") {
        return supports_cpp23preview ? "/std:c++23preview" : "/std:c++latest";
    }
    if (cxx_standard == "c++11" || cxx_standard == "gnu++11" || cxx_standard == "c++14" ||
        cxx_standard == "gnu++14") {
        return "/std:c++14";
    }
    if (cxx_standard == "c++17" || cxx_standard == "gnu++17") {
        return "/std:c++17";
    }
    if (cxx_standard == "c++20" || cxx_standard == "gnu++20" || cxx_standard == "c++2a" ||
        cxx_standard == "gnu++2a") {
        return "/std:c++20";
    }
    if (cxx_standard == "c++26" || cxx_standard == "gnu++26" || cxx_standard == "c++2c" ||
        cxx_standard == "gnu++2c") {
        return "/std:c++latest";
    }
    if (cxx_standard.starts_with("/std:") || cxx_standard.starts_with("-std:")) {
        return std::string(cxx_standard);
    }
    return "/std:c++latest";
}

#ifndef _WIN32
[[nodiscard]] bool is_executable_file(const std::filesystem::path& p) noexcept {
    std::error_code ec;
    const auto st = std::filesystem::status(p, ec);
    if (ec || !std::filesystem::is_regular_file(st)) {
        return false;
    }
    const auto perms = st.permissions();
    constexpr auto kAnyExec = std::filesystem::perms::owner_exec |
                              std::filesystem::perms::group_exec |
                              std::filesystem::perms::others_exec;
    return (perms & kAnyExec) != std::filesystem::perms::none;
}
#endif

void push_unique_import(std::vector<std::string>& imports, std::string name) {
    if (std::ranges::find(imports, name) == imports.end()) {
        imports.push_back(std::move(name));
    }
}

[[nodiscard]] std::string_view trim_ws(std::string_view s) noexcept {
    while (!s.empty() &&
           (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n')) {
        s.remove_prefix(1);
    }
    while (!s.empty() &&
           (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) {
        s.remove_suffix(1);
    }
    return s;
}

[[nodiscard]] std::filesystem::path make_unique_scan_json_path() {
    static std::atomic<std::uint64_t> seq{0};
    const auto id = seq.fetch_add(1, std::memory_order_relaxed);
    const auto tid_hash = std::hash<std::thread::id>{}(std::this_thread::get_id());
    std::error_code ec;
    const auto tmp_dir = std::filesystem::temp_directory_path(ec);
    const auto base = (ec || tmp_dir.empty()) ? std::filesystem::path(".") : tmp_dir;
    return base / std::format("argo-msvc-scan-{}-{:x}.json", id, tid_hash);
}

struct ScanDepsCache {
    std::mutex mtx;
    std::map<std::string, std::optional<std::string>, std::less<>> env_entries;
    std::map<std::string, std::optional<std::string>, std::less<>> runner_entries;
};

[[nodiscard]] ScanDepsCache& scan_deps_cache() {
    static ScanDepsCache cache;
    return cache;
}

[[nodiscard]] std::string make_scan_deps_env_key() {
    const char* path_env = std::getenv("PATH");
    const char* vs_env = std::getenv("VSINSTALLDIR");
    std::string key;
    if (path_env != nullptr) {
        key += path_env;
    }
    key.push_back('\x1f');
    if (vs_env != nullptr) {
        key += vs_env;
    }
    return key;
}

} // namespace

void clear_scan_deps_cache() {
    auto& cache = scan_deps_cache();
    std::scoped_lock lock(cache.mtx);
    cache.env_entries.clear();
    cache.runner_entries.clear();
}

std::expected<ScannerMode, std::string> parse_scanner_mode(std::string_view text) {
    if (text == "auto") {
        return ScannerMode::Auto;
    }
    if (text == "fast") {
        return ScannerMode::Fast;
    }
    if (text == "clang-scan-deps") {
        return ScannerMode::ClangScanDeps;
    }
    return std::unexpected(std::format(
        "invalid scanner mode '{}' (expected 'auto', 'fast', or 'clang-scan-deps')", text));
}

std::expected<std::string, std::string> discover_clang_scan_deps() {
    const std::string env_key = make_scan_deps_env_key();
    {
        auto& cache = scan_deps_cache();
        std::scoped_lock lock(cache.mtx);
        if (const auto it = cache.env_entries.find(env_key); it != cache.env_entries.end()) {
            if (it->second.has_value()) {
                return *it->second;
            }
#ifdef _WIN32
            return std::unexpected(
                "clang-scan-deps.exe not found on PATH, Visual Studio LLVM, or C:\\Program Files\\LLVM\\bin");
#else
            return std::unexpected(
                "clang-scan-deps not found on PATH (tried 'clang-scan-deps-21' and 'clang-scan-deps')");
#endif
        }
    }

    std::optional<std::string> resolved;
#ifdef _WIN32
    if (const auto found = argo::toolchain::discover_windows_llvm_tool("clang-scan-deps")) {
        resolved = found->string();
    }
#else
    constexpr std::array<std::string_view, 2> kCandidates = {
        "clang-scan-deps-21",
        "clang-scan-deps",
    };

    const char* path_env = std::getenv("PATH");
    if (path_env != nullptr && path_env[0] != '\0') {
        for (const std::string_view candidate : kCandidates) {
            std::string_view remaining(path_env);
            while (!remaining.empty()) {
                const std::size_t sep = remaining.find(':');
                const std::string_view dir =
                    (sep == std::string_view::npos) ? remaining : remaining.substr(0, sep);
                if (!dir.empty()) {
                    const auto full = std::filesystem::path(dir) / candidate;
                    if (is_executable_file(full)) {
                        resolved = std::string(candidate);
                        break;
                    }
                }
                if (sep == std::string_view::npos) {
                    break;
                }
                remaining.remove_prefix(sep + 1);
            }
            if (resolved.has_value()) {
                break;
            }
        }
    }
#endif

    {
        auto& cache = scan_deps_cache();
        std::scoped_lock lock(cache.mtx);
        cache.env_entries.insert_or_assign(env_key, resolved);
    }

    if (resolved.has_value()) {
        return *resolved;
    }
#ifdef _WIN32
    return std::unexpected(
        "clang-scan-deps.exe not found on PATH, Visual Studio LLVM, or C:\\Program Files\\LLVM\\bin");
#else
    return std::unexpected(
        "clang-scan-deps not found on PATH (tried 'clang-scan-deps-21' and 'clang-scan-deps')");
#endif
}

std::expected<std::string, std::string>
discover_clang_scan_deps(argo::process::ProcessRunner& runner) {
    const std::string env_key = make_scan_deps_env_key();
    {
        auto& cache = scan_deps_cache();
        std::scoped_lock lock(cache.mtx);
        if (const auto it = cache.runner_entries.find(env_key); it != cache.runner_entries.end()) {
            if (it->second.has_value()) {
                return *it->second;
            }
            return std::unexpected(
                "clang-scan-deps not found (tried 'clang-scan-deps-21' and 'clang-scan-deps'); "
                "install clang-tools to use P1689R5 module scanning");
        }
    }

    std::vector<std::string> candidates = {
        "clang-scan-deps-21",
        "clang-scan-deps",
    };
#ifdef _WIN32
    if (const auto win_path = argo::toolchain::discover_windows_llvm_tool("clang-scan-deps")) {
        const std::string full = win_path->string();
        if (std::ranges::find(candidates, full) == candidates.end()) {
            candidates.push_back(full);
        }
    }
#endif

    std::optional<std::string> resolved;
    for (const auto& candidate : candidates) {
        argo::process::CommandSpec probe;
        probe.args = {candidate, "--version"};
        probe.capture_output = true;
        const auto res = runner.run(probe);
        if (res && res->exit_code == 0) {
            resolved = candidate;
            break;
        }
    }

    {
        auto& cache = scan_deps_cache();
        std::scoped_lock lock(cache.mtx);
        cache.runner_entries.insert_or_assign(env_key, resolved);
    }

    if (resolved.has_value()) {
        return *resolved;
    }
    return std::unexpected(
        "clang-scan-deps not found (tried 'clang-scan-deps-21' and 'clang-scan-deps'); "
        "install clang-tools to use P1689R5 module scanning");
}

std::expected<ModuleDeps, std::string> parse_p1689_json(std::string_view json_text) {
    // Strip optional UTF-8 BOM (e.g. if emitted by Windows tooling).
    if (json_text.size() >= 3 && static_cast<unsigned char>(json_text[0]) == 0xEF &&
        static_cast<unsigned char>(json_text[1]) == 0xBB &&
        static_cast<unsigned char>(json_text[2]) == 0xBF) {
        json_text.remove_prefix(3);
    }

    const auto root = argo::json::parse_json(json_text);
    if (!root) {
        return std::unexpected(std::format("invalid P1689R5 JSON: {}", root.error()));
    }
    if (!root->is_object()) {
        return std::unexpected("invalid P1689R5 JSON: expected root object");
    }

    const auto* rules_val = root->find("rules");
    if (rules_val == nullptr || !rules_val->is_array()) {
        return std::unexpected("invalid P1689R5 JSON: missing 'rules' array");
    }
    const auto* rules = rules_val->as_array();
    if (rules->empty()) {
        return ModuleDeps{};
    }

    const auto& rule = (*rules)[0];
    if (!rule.is_object()) {
        return std::unexpected("invalid P1689R5 JSON: rules[0] must be an object");
    }

    ModuleDeps deps;

    if (const auto* provides_val = rule.find("provides")) {
        const auto* provides = provides_val->as_array();
        if (provides == nullptr) {
            return std::unexpected("invalid P1689R5 JSON: 'provides' must be an array");
        }
        if (!provides->empty()) {
            const auto& prov = (*provides)[0];
            if (!prov.is_object()) {
                return std::unexpected("invalid P1689R5 JSON: provides[0] must be an object");
            }
            const auto* name_val = prov.find("logical-name");
            if (name_val == nullptr || name_val->as_string() == nullptr ||
                name_val->as_string()->empty()) {
                return std::unexpected(
                    "invalid P1689R5 JSON: provides[0] missing non-empty 'logical-name'");
            }
            const std::string& logical_name = *name_val->as_string();

            // Per P1689R5, `is-interface` defaults to true when omitted.
            bool is_interface = true;
            if (const auto* iface_val = prov.find("is-interface")) {
                if (const auto* b = iface_val->as_bool()) {
                    is_interface = *b;
                } else {
                    return std::unexpected(
                        "invalid P1689R5 JSON: 'is-interface' must be a boolean");
                }
            }

            const std::size_t colon = logical_name.find(':');
            if (colon != std::string::npos) {
                deps.is_partition = true;
                deps.primary_module = logical_name.substr(0, colon);
            } else {
                deps.is_partition = false;
                deps.primary_module = logical_name;
            }

            if (is_interface) {
                deps.exported_module = logical_name;
            } else {
                deps.impl_module = logical_name;
            }
        }
    }

    if (const auto* requires_val = rule.find("requires")) {
        const auto* reqs = requires_val->as_array();
        if (reqs == nullptr) {
            return std::unexpected("invalid P1689R5 JSON: 'requires' must be an array");
        }
        for (const auto& req : *reqs) {
            if (!req.is_object()) {
                return std::unexpected("invalid P1689R5 JSON: 'requires' entry must be an object");
            }
            const auto* name_val = req.find("logical-name");
            if (name_val == nullptr || name_val->as_string() == nullptr ||
                name_val->as_string()->empty()) {
                return std::unexpected(
                    "invalid P1689R5 JSON: 'requires' entry missing non-empty 'logical-name'");
            }
            std::string req_name = *name_val->as_string();
            if (!req_name.empty() && req_name[0] == ':' && !deps.primary_module.empty()) {
                req_name = deps.primary_module + req_name;
            }
            push_unique_import(deps.imports, std::move(req_name));
        }
    }

    return deps;
}

std::expected<ModuleDeps, std::string>
scan_file_p1689(const std::filesystem::path& file, std::string_view compiler,
                std::span<const std::string> extra_compile_flags, std::string_view scan_deps_bin,
                argo::process::ProcessRunner& runner, std::string_view cxx_standard,
                std::string_view stdlib_name,
                const std::map<std::string, std::string>& env_overrides) {
    if (scan_deps_bin.empty()) {
        return std::unexpected("clang-scan-deps executable path is empty");
    }
    if (compiler.empty()) {
        return std::unexpected("compiler path is empty for clang-scan-deps");
    }

    argo::process::CommandSpec spec;
    spec.args.reserve(12 + extra_compile_flags.size());
    spec.args.emplace_back(scan_deps_bin);
    spec.args.emplace_back("-format=p1689");
    spec.args.emplace_back("--");
    spec.args.emplace_back(compiler);

    if (is_clang_cl_compiler(compiler)) {
        spec.args.emplace_back("/nologo");
        spec.args.push_back(msvc_scan_std_flag(cxx_standard));
        for (const auto& flag : extra_compile_flags) {
            spec.args.push_back(flag);
        }
        spec.args.push_back(file.string());
        spec.args.emplace_back("/c");
        spec.args.emplace_back("/FoNUL");
    } else {
        spec.args.push_back(std::format(
            "-std={}", cxx_standard.empty() ? std::string_view{"c++23"} : cxx_standard));
#ifdef _WIN32
        const bool is_windows_host = true;
#else
        const bool is_windows_host = false;
#endif
        const bool use_libcxx =
            (stdlib_name == "libc++") || (stdlib_name.empty() && !is_windows_host);
        if (use_libcxx) {
            spec.args.emplace_back("-stdlib=libc++");
        }
        for (const auto& flag : extra_compile_flags) {
            spec.args.push_back(flag);
        }
        spec.args.emplace_back("-x");
        spec.args.emplace_back("c++-module");
        spec.args.push_back(file.string());
        spec.args.emplace_back("-c");
        spec.args.emplace_back("-o");
        spec.args.emplace_back((is_windows_host || stdlib_name == "msvc-stl") ? "NUL"
                                                                              : "/dev/null");
    }

    spec.capture_stderr_separately = true;
    spec.env_overrides = env_overrides;

    const auto res = runner.run(spec);
    if (!res) {
        return std::unexpected(std::format("failed to run '{}' on '{}': {}", scan_deps_bin,
                                           file.string(), res.error()));
    }
    if (res->exit_code != 0) {
        const std::string_view err =
            !res->stderr_output.empty() ? trim_ws(res->stderr_output) : trim_ws(res->output);
        return std::unexpected(std::format("clang-scan-deps failed on '{}' (exit {}): {}",
                                           file.string(), res->exit_code, err));
    }

    const std::string_view stdout_view =
        (res->stdout_output.empty() && res->stderr_output.empty() && !res->output.empty())
            ? std::string_view(res->output)
            : std::string_view(res->stdout_output);
    return parse_p1689_json(stdout_view);
}

std::expected<ModuleDeps, std::string>
scan_file_p1689_msvc(const std::filesystem::path& file, std::string_view cl_exe,
                     std::span<const std::string> extra_compile_flags,
                     argo::process::ProcessRunner& runner, std::string_view cxx_standard,
                     const std::map<std::string, std::string>& env_overrides,
                     bool supports_cpp23preview) {
    if (cl_exe.empty()) {
        return std::unexpected("MSVC cl.exe path is empty for /scanDependencies");
    }

    const auto tmp_json = make_unique_scan_json_path();
    struct TempJsonCleaner {
        std::filesystem::path p;
        ~TempJsonCleaner() {
            std::error_code ec;
            std::filesystem::remove(p, ec);
        }
    } cleaner{tmp_json};

    argo::process::CommandSpec spec;
    spec.args.reserve(10 + extra_compile_flags.size());
    spec.args.emplace_back(cl_exe);
    spec.args.emplace_back("/nologo");
    spec.args.emplace_back("/TP");
    spec.args.push_back(msvc_scan_std_flag(cxx_standard, supports_cpp23preview));
    for (const auto& flag : extra_compile_flags) {
        spec.args.push_back(flag);
    }
    spec.args.emplace_back("/scanDependencies");
    spec.args.push_back(tmp_json.string());
    spec.args.emplace_back("/c");
    spec.args.emplace_back("/FoNUL");
    spec.args.push_back(file.string());
    spec.capture_stderr_separately = true;
    spec.env_overrides = env_overrides;

    const auto res = runner.run(spec);
    if (!res) {
        return std::unexpected(std::format("failed to run '{}' /scanDependencies on '{}': {}",
                                           cl_exe, file.string(), res.error()));
    }
    if (res->exit_code != 0) {
        const std::string_view err =
            !res->stderr_output.empty() ? trim_ws(res->stderr_output) : trim_ws(res->output);
        return std::unexpected(std::format("MSVC /scanDependencies failed on '{}' (exit {}): {}",
                                           file.string(), res->exit_code, err));
    }

    std::string json_payload;
    if (const auto file_txt = argo::fs::read_text_file(tmp_json)) {
        json_payload = *file_txt;
    } else if (!res->stdout_output.empty()) {
        // Fallback for mocked ProcessRunner tests that emit JSON directly on stdout.
        json_payload = res->stdout_output;
    } else if (!res->output.empty()) {
        json_payload = res->output;
    } else {
        return std::unexpected(std::format(
            "MSVC /scanDependencies did not write expected JSON output '{}'", tmp_json.string()));
    }

    return parse_p1689_json(json_payload);
}

std::expected<DualScanResult, std::string>
scan_file_dual_engine(const std::filesystem::path& file, std::string_view source_text,
                      ScannerMode mode, std::string_view compiler,
                      std::span<const std::string> extra_compile_flags,
                      std::string_view scan_deps_bin, argo::process::ProcessRunner& runner,
                      std::string_view cxx_standard, std::string_view stdlib_name,
                      const std::map<std::string, std::string>& env_overrides, bool is_msvc_cl) {
    if (mode == ScannerMode::Fast) {
        return DualScanResult{scan_module_deps(source_text), false, std::nullopt};
    }

    ModuleDeps fast_deps = scan_module_deps(source_text);
    if (mode == ScannerMode::Auto && !fast_deps.has_conditional_import) {
        return DualScanResult{std::move(fast_deps), false, std::nullopt};
    }

    std::expected<ModuleDeps, std::string> p1689;
    if (is_msvc_cl || is_msvc_cl_compiler(compiler)) {
        p1689 = scan_file_p1689_msvc(file, compiler, extra_compile_flags, runner, cxx_standard,
                                     env_overrides);
    } else {
        std::string resolved_bin(scan_deps_bin);
        if (resolved_bin.empty()) {
            auto discovered = discover_clang_scan_deps(runner);
            if (!discovered) {
                if (mode == ScannerMode::Auto) {
                    return DualScanResult{
                        std::move(fast_deps),
                        false,
                        std::format(
                            "conditional module/import directives detected in '{}', "
                            "but clang-scan-deps was not found; falling back to fast scanner",
                            file.string()),
                    };
                }
                return std::unexpected(std::move(discovered.error()));
            }
            resolved_bin = std::move(*discovered);
        }
        p1689 = scan_file_p1689(file, compiler, extra_compile_flags, resolved_bin, runner,
                                cxx_standard, stdlib_name, env_overrides);
    }

    if (!p1689) {
        return std::unexpected(std::move(p1689.error()));
    }

    p1689->has_conditional_import = fast_deps.has_conditional_import;
    // P1689R5 omits `provides` for non-partition module implementation units
    // (`module foo;`), representing them only via `requires: [foo]`. Preserve
    // `impl_module` / `primary_module` detected by the fast scanner in that case.
    if (!p1689->exported_module && !p1689->impl_module && fast_deps.impl_module &&
        !fast_deps.is_partition) {
        p1689->impl_module = fast_deps.impl_module;
        p1689->primary_module = fast_deps.primary_module;
    }

    return DualScanResult{std::move(*p1689), true, std::nullopt};
}

} // namespace argo::scanner
