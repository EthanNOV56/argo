export module argo.scan_deps;

import std;
import argo.fs;
import argo.json;
import argo.process;
import argo.scanner;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.scan_deps`)
// P1689R5 JSON parser, `clang-scan-deps` adapter, and dual-engine C++23 module
// dependency scanner (`auto` / `fast` / `clang-scan-deps`).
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

// Locates `clang-scan-deps-21` then `clang-scan-deps` on `PATH`.
[[nodiscard]] std::expected<std::string, std::string> discover_clang_scan_deps();

// Probes `clang-scan-deps-21` then `clang-scan-deps` via `runner` (`--version`).
[[nodiscard]] std::expected<std::string, std::string>
discover_clang_scan_deps(argo::process::ProcessRunner& runner);

// Parses a P1689R5 JSON document emitted by `clang-scan-deps -format=p1689` into
// `ModuleDeps` (supporting primary interfaces, interface/internal partitions,
// and module requirements).
[[nodiscard]] std::expected<ModuleDeps, std::string> parse_p1689_json(std::string_view json_text);

// Invokes `clang-scan-deps -format=p1689` on `file` and parses the resulting
// P1689R5 JSON payload.
[[nodiscard]] std::expected<ModuleDeps, std::string>
scan_file_p1689(const std::filesystem::path& file, std::string_view compiler,
                std::span<const std::string> extra_compile_flags, std::string_view scan_deps_bin,
                argo::process::ProcessRunner& runner, std::string_view cxx_standard = "c++23");

// Dual-engine module scanner per Spec §2.6:
// - `Fast`: always uses built-in `scan_module_deps`.
// - `ClangScanDeps`: always delegates to `clang-scan-deps` P1689R5.
// - `Auto`: uses built-in scanner; delegates to P1689R5 iff
//   `has_conditional_import == true` and `clang-scan-deps` is available
//   (otherwise falls back to fast scan with a diagnostic warning).
[[nodiscard]] std::expected<DualScanResult, std::string>
scan_file_dual_engine(const std::filesystem::path& file, std::string_view source_text,
                      ScannerMode mode, std::string_view compiler,
                      std::span<const std::string> extra_compile_flags,
                      std::string_view scan_deps_bin, argo::process::ProcessRunner& runner,
                      std::string_view cxx_standard = "c++23");

} // namespace argo::scanner

// ---------------------------------------------------------------------------
// Implementations
// ---------------------------------------------------------------------------

namespace argo::scanner {

namespace {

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

} // namespace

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
                        return std::string(candidate);
                    }
                }
                if (sep == std::string_view::npos) {
                    break;
                }
                remaining.remove_prefix(sep + 1);
            }
        }
    }

    return std::unexpected(
        "clang-scan-deps not found on PATH (tried 'clang-scan-deps-21' and 'clang-scan-deps')");
}

std::expected<std::string, std::string>
discover_clang_scan_deps(argo::process::ProcessRunner& runner) {
    constexpr std::array<std::string_view, 2> kCandidates = {
        "clang-scan-deps-21",
        "clang-scan-deps",
    };

    for (const std::string_view candidate : kCandidates) {
        argo::process::CommandSpec probe;
        probe.args = {std::string(candidate), "--version"};
        probe.capture_output = true;
        const auto res = runner.run(probe);
        if (res && res->exit_code == 0) {
            return std::string(candidate);
        }
    }
    return std::unexpected(
        "clang-scan-deps not found (tried 'clang-scan-deps-21' and 'clang-scan-deps'); "
        "install clang-tools to use P1689R5 module scanning");
}

std::expected<ModuleDeps, std::string> parse_p1689_json(std::string_view json_text) {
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
                argo::process::ProcessRunner& runner, std::string_view cxx_standard) {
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
    spec.args.push_back(
        std::format("-std={}", cxx_standard.empty() ? std::string_view{"c++23"} : cxx_standard));
    spec.args.emplace_back("-stdlib=libc++");
    for (const auto& flag : extra_compile_flags) {
        spec.args.push_back(flag);
    }
    spec.args.emplace_back("-x");
    spec.args.emplace_back("c++-module");
    spec.args.push_back(file.string());
    spec.args.emplace_back("-c");
    spec.args.emplace_back("-o");
    spec.args.emplace_back("/dev/null");
    spec.capture_stderr_separately = true;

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

std::expected<DualScanResult, std::string>
scan_file_dual_engine(const std::filesystem::path& file, std::string_view source_text,
                      ScannerMode mode, std::string_view compiler,
                      std::span<const std::string> extra_compile_flags,
                      std::string_view scan_deps_bin, argo::process::ProcessRunner& runner,
                      std::string_view cxx_standard) {
    if (mode == ScannerMode::Fast) {
        return DualScanResult{scan_module_deps(source_text), false, std::nullopt};
    }

    ModuleDeps fast_deps = scan_module_deps(source_text);
    if (mode == ScannerMode::Auto && !fast_deps.has_conditional_import) {
        return DualScanResult{std::move(fast_deps), false, std::nullopt};
    }

    std::string resolved_bin(scan_deps_bin);
    if (resolved_bin.empty()) {
        auto discovered = discover_clang_scan_deps(runner);
        if (!discovered) {
            if (mode == ScannerMode::Auto) {
                return DualScanResult{
                    std::move(fast_deps),
                    false,
                    std::format("conditional module/import directives detected in '{}', "
                                "but clang-scan-deps was not found; falling back to fast scanner",
                                file.string()),
                };
            }
            return std::unexpected(std::move(discovered.error()));
        }
        resolved_bin = std::move(*discovered);
    }

    auto p1689 =
        scan_file_p1689(file, compiler, extra_compile_flags, resolved_bin, runner, cxx_standard);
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
