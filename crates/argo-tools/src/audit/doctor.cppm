export module argo.build.doctor;

import std;
import argo.fs;
import argo.process;
import argo.toolchain.vs_env;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.build.doctor`)
// Environment & toolchain diagnostics (`argo doctor`):
// - On Unix: probes C++23 compilers (`clang++-22..19`/`clang++`,
//   `g++-16`/`g++-15`/`g++`), std module sources (`std.cppm`, `bits/std.cc`),
//   fast linkers (`mold`, `ld.lld`), `ar`, and companion developer tools.
// - On Windows: probes Visual Studio / MSVC (`cl.exe`, `link.exe`, `lib.exe`,
//   MSVC STL `std.ixx`, `vs_env` active Dev Shell vs cached snapshot), Windows
//   LLVM/Clang tools (`clang++.exe`, `clang-cl.exe`, `lld-link.exe`,
//   `llvm-lib.exe`, `clang-scan-deps.exe`, `clangd.exe`, `clang-format.exe`,
//   `clang-tidy.exe`, `llvm-profdata.exe`), and Windows system tools.
// - Summarizes global cache directory usage (`std/`, `git/`, `registry/`, `cas/`).
// - Renders human-readable (plain or ANSI) and JSON diagnostic reports.
// ---------------------------------------------------------------------------

export namespace argo::build {

enum class DoctorStatus {
    Ok,
    Warn,
    Missing,
};

struct DoctorCheck {
    std::string name;
    DoctorStatus status = DoctorStatus::Ok;
    std::string detail = {};
    std::string hint = {};
};

struct CacheDirStats {
    std::string name;
    std::filesystem::path path;
    bool exists = false;
    std::size_t file_count = 0;
    std::uintmax_t total_bytes = 0;
};

struct DoctorReport {
    std::vector<DoctorCheck> checks = {};
    std::filesystem::path cache_root = {};
    std::vector<CacheDirStats> cache_breakdown = {};
    std::size_t ok_count = 0;
    std::size_t warn_count = 0;
    std::size_t missing_count = 0;

    // Returns true iff zero Missing checks (and zero Warn checks when `strict == true`).
    [[nodiscard]] bool is_healthy(bool strict = false) const noexcept {
        if (missing_count > 0) {
            return false;
        }
        return !strict || warn_count == 0;
    }
};

// Formats a byte count into a concise human-readable unit (`B`, `KiB`, `MiB`, `GiB`).
[[nodiscard]] std::string format_byte_size(std::uintmax_t bytes);

// Extracts the GCC major version from a `g++ --version` line
// (e.g. "g++-16 (Ubuntu 16...) 16.0.1" -> 16, "g++ (GCC) 15.2.1" -> 15).
[[nodiscard]] std::optional<int> parse_gcc_major_version(std::string_view version_line) noexcept;

// Extracts the libstdc++ major version from a `bits/std.cc` path
// (e.g. "/usr/include/c++/15/bits/std.cc" -> 15).
[[nodiscard]] std::optional<int> parse_std_cc_major_version(std::string_view std_cc_path) noexcept;

// Soft size threshold (256 MiB) for the global `std/` BMI cache before `argo doctor`
// surfaces a cleanup hint (`argo clean --std-cache`).
inline constexpr std::uintmax_t kStdCacheSoftThresholdBytes =
    std::uintmax_t{256} * 1024ULL * 1024ULL;

// Evaluates the `std.cc` doctor check, emitting `DoctorStatus::Warn` when both
// `g++` and `std.cc` are present with differing major versions.
[[nodiscard]] DoctorCheck evaluate_std_cc_check(const std::optional<std::filesystem::path>& std_cc,
                                                std::optional<int> gcc_major, bool has_gcc,
                                                bool has_std_cppm);

// Evaluates the global `cache` doctor check, surfacing an actionable cleanup hint
// when `std_cache_bytes >= std_threshold_bytes` (default: 256 MiB).
[[nodiscard]] DoctorCheck
evaluate_cache_check(const std::filesystem::path& cache_root, bool root_exists,
                     std::size_t total_files, std::uintmax_t total_bytes,
                     std::uintmax_t std_cache_bytes,
                     std::uintmax_t std_threshold_bytes = kStdCacheSoftThresholdBytes);

// Evaluates the optional Windows `msvc-asan` doctor check. Emits `DoctorStatus::Ok`
// with the discovered runtime path when installed, or `DoctorStatus::Warn` (never
// `Missing`) with an actionable install/fallback message when absent.
[[nodiscard]] DoctorCheck
evaluate_msvc_asan_check(const std::optional<std::filesystem::path>& asan_runtime);

// Probes host toolchain binaries, C++23 std module sources, companion tools,
// and global cache directory breakdown.
[[nodiscard]] DoctorReport
run_doctor(argo::process::ProcessRunner& runner,
           const std::optional<std::filesystem::path>& cache_root_override = std::nullopt,
           std::uintmax_t std_cache_hint_threshold_bytes = kStdCacheSoftThresholdBytes);

// Formats a human-readable diagnostic table (with optional ANSI color highlights).
[[nodiscard]] std::string format_doctor_report(const DoctorReport& report, bool use_ansi = false);

// Formats a structured RFC 8259 JSON diagnostic report.
[[nodiscard]] std::string format_doctor_json(const DoctorReport& report);

} // namespace argo::build

// ---------------------------------------------------------------------------
// Implementations
// ---------------------------------------------------------------------------

namespace argo::build {

namespace {

[[nodiscard]] std::optional<int> parse_major_version(std::string_view version_line) noexcept {
    constexpr std::string_view kMarker = "version ";
    const std::size_t pos = version_line.find(kMarker);
    if (pos == std::string_view::npos) {
        return std::nullopt;
    }
    std::string_view rest = version_line.substr(pos + kMarker.size());
    while (!rest.empty() && (rest.front() == ' ' || rest.front() == '\t')) {
        rest.remove_prefix(1);
    }
    if (rest.empty()) {
        return std::nullopt;
    }
    int major = 0;
    const char* const begin = rest.data();
    const char* const end = rest.data() + rest.size();
    const auto [ptr, ec] = std::from_chars(begin, end, major);
    if (ec != std::errc{} || ptr == begin || major <= 0) {
        return std::nullopt;
    }
    return major;
}

struct ProbeHit {
    std::string binary;
    std::string version_line;
};

#ifdef _WIN32

[[nodiscard]] std::string extract_best_version_line(std::string_view text) {
    std::string first_nonempty;
    std::size_t pos = 0;
    while (pos < text.size()) {
        const std::size_t nl = text.find('\n', pos);
        std::string_view line =
            (nl == std::string_view::npos) ? text.substr(pos) : text.substr(pos, nl - pos);
        while (!line.empty() &&
               (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) {
            line.remove_suffix(1);
        }
        while (!line.empty() && (line.front() == ' ' || line.front() == '\t')) {
            line.remove_prefix(1);
        }
        if (!line.empty()) {
            if (first_nonempty.empty()) {
                first_nonempty = std::string(line);
            }
            if (line.find("version") != std::string_view::npos ||
                line.find("Version") != std::string_view::npos ||
                line.find("LLD") != std::string_view::npos ||
                line.find("OVERVIEW") != std::string_view::npos ||
                line.find("bsdtar") != std::string_view::npos) {
                return std::string(line);
            }
        }
        if (nl == std::string_view::npos) {
            break;
        }
        pos = nl + 1;
    }
    return first_nonempty;
}

[[nodiscard]] std::optional<ProbeHit>
probe_win_tool(argo::process::ProcessRunner& runner, std::span<const std::string> candidates,
               std::span<const std::string_view> extra_args,
               const std::map<std::string, std::string>& env_overrides = {},
               bool allow_nonzero_with_banner = false) {
    std::vector<std::string> seen;
    for (const auto& cand : candidates) {
        if (cand.empty() || std::ranges::find(seen, cand) != seen.end()) {
            continue;
        }
        seen.push_back(cand);
        argo::process::CommandSpec spec;
        spec.args.reserve(1 + extra_args.size());
        spec.args.push_back(cand);
        for (const std::string_view a : extra_args) {
            spec.args.emplace_back(a);
        }
        spec.capture_output = true;
        spec.env_overrides = env_overrides;
        const auto res = runner.run(spec);
        if (!res) {
            continue;
        }
        const std::string detail = extract_best_version_line(res->output);
        if (res->exit_code == 0 || (allow_nonzero_with_banner && !detail.empty())) {
            return ProbeHit{cand, detail.empty() ? cand : detail};
        }
    }
    return std::nullopt;
}

[[nodiscard]] std::string normalize_win_path_key(std::string_view raw) {
    while (!raw.empty() && (raw.front() == ' ' || raw.front() == '\t' || raw.front() == '"')) {
        raw.remove_prefix(1);
    }
    while (!raw.empty() && (raw.back() == ' ' || raw.back() == '\t' || raw.back() == '"')) {
        raw.remove_suffix(1);
    }
    std::string out;
    out.reserve(raw.size());
    for (const char c : raw) {
        if (c == '\\') {
            out.push_back('/');
        } else if (c >= 'A' && c <= 'Z') {
            out.push_back(static_cast<char>(c - 'A' + 'a'));
        } else {
            out.push_back(c);
        }
    }
    while (out.size() > 1 && out.back() == '/') {
        if (out.size() == 3 && out[1] == ':') {
            break;
        }
        out.pop_back();
    }
    return out;
}

[[nodiscard]] std::optional<std::filesystem::path> resolve_windows_argo_bin_dir() {
    if (const char* argo_home = std::getenv("ARGO_HOME");
        argo_home != nullptr && argo_home[0] != '\0') {
        return std::filesystem::path(argo_home) / "bin";
    }
    if (const char* userprofile = std::getenv("USERPROFILE");
        userprofile != nullptr && userprofile[0] != '\0') {
        return std::filesystem::path(userprofile) / ".argo" / "bin";
    }
    return std::nullopt;
}

[[nodiscard]] bool is_dir_on_windows_path(const std::filesystem::path& target_dir) {
    const char* path_env = std::getenv("PATH");
    if (path_env == nullptr || path_env[0] == '\0') {
        return false;
    }
    const std::string target_key = normalize_win_path_key(target_dir.string());
    if (target_key.empty()) {
        return false;
    }
    std::string_view rem(path_env);
    while (true) {
        const std::size_t sep = rem.find(';');
        const std::string_view entry = (sep == std::string_view::npos) ? rem : rem.substr(0, sep);
        if (!entry.empty() && normalize_win_path_key(entry) == target_key) {
            return true;
        }
        if (sep == std::string_view::npos) {
            break;
        }
        rem.remove_prefix(sep + 1);
    }
    return false;
}

[[nodiscard]] std::string lookup_windows_sdk_summary(const argo::toolchain::VsEnv& vs) {
    auto lookup = [&](const char* key) -> std::string {
        if (const auto it = vs.env_overrides.find(key);
            it != vs.env_overrides.end() && !it->second.empty()) {
            return it->second;
        }
        if (const char* v = std::getenv(key); v != nullptr && v[0] != '\0') {
            return std::string(v);
        }
        return {};
    };
    std::string ver = lookup("WindowsSDKVersion");
    while (!ver.empty() && (ver.back() == '\\' || ver.back() == '/')) {
        ver.pop_back();
    }
    if (!ver.empty()) {
        return "SDK " + ver;
    }
    const std::string dir = lookup("WindowsSdkDir");
    if (!dir.empty()) {
        return "SDK " + dir;
    }
    return {};
}

#else

[[nodiscard]] std::string trim_first_line(std::string_view text) {
    const std::size_t nl = text.find('\n');
    std::string_view line = (nl == std::string_view::npos) ? text : text.substr(0, nl);
    while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) {
        line.remove_suffix(1);
    }
    while (!line.empty() && (line.front() == ' ' || line.front() == '\t')) {
        line.remove_prefix(1);
    }
    return std::string(line);
}

[[nodiscard]] std::optional<ProbeHit>
probe_first_tool(argo::process::ProcessRunner& runner,
                 std::span<const std::string_view> candidates) {
    for (const std::string_view cand : candidates) {
        argo::process::CommandSpec spec;
        spec.args = {std::string(cand), "--version"};
        spec.capture_output = true;
        const auto res = runner.run(spec);
        if (res && res->exit_code == 0) {
            std::string detail = trim_first_line(res->output);
            if (detail.empty()) {
                detail = std::string(cand);
            }
            return ProbeHit{std::string(cand), std::move(detail)};
        }
    }
    return std::nullopt;
}

[[nodiscard]] std::optional<std::filesystem::path>
find_first_existing_file(std::span<const std::string_view> candidates) {
    for (const std::string_view cand : candidates) {
        const std::filesystem::path p(cand);
        const auto ex = argo::fs::exists(p);
        if (ex && *ex) {
            return p;
        }
    }
    return std::nullopt;
}

[[nodiscard]] std::optional<std::filesystem::path>
find_std_cc_for_gcc(std::span<const std::string_view> candidates,
                    std::optional<int> gcc_major) {
    if (gcc_major) {
        const std::array<std::string, 2> preferred = {
            std::format("/usr/include/c++/{}/bits/std.cc", *gcc_major),
            std::format("/usr/local/include/c++/{}/bits/std.cc", *gcc_major),
        };
        for (const auto& cand : preferred) {
            const std::filesystem::path p(cand);
            const auto ex = argo::fs::exists(p);
            if (ex && *ex) {
                return p;
            }
        }
        for (const std::string_view cand : candidates) {
            if (parse_std_cc_major_version(cand) == gcc_major) {
                const std::filesystem::path p(cand);
                const auto ex = argo::fs::exists(p);
                if (ex && *ex) {
                    return p;
                }
            }
        }
    }
    return find_first_existing_file(candidates);
}

#endif

[[nodiscard]] std::filesystem::path
resolve_doctor_cache_root(const std::optional<std::filesystem::path>& override_root) {
    if (override_root && !override_root->empty()) {
        return *override_root;
    }
    if (const char* env_cache = std::getenv("ARGO_CACHE_DIR");
        env_cache != nullptr && env_cache[0] != '\0') {
        const std::string_view val(env_cache);
        if (val != "off" && val != "none" && val != "0") {
            return std::filesystem::path(val);
        }
    }
#ifdef _WIN32
    if (const char* local_app_data = std::getenv("LOCALAPPDATA");
        local_app_data != nullptr && local_app_data[0] != '\0') {
        return std::filesystem::path(local_app_data) / "argo" / "cache";
    }
    if (const char* userprofile = std::getenv("USERPROFILE");
        userprofile != nullptr && userprofile[0] != '\0') {
        return std::filesystem::path(userprofile) / ".argo" / "cache";
    }
    std::error_code ec;
    if (const auto tmp = std::filesystem::temp_directory_path(ec); !ec && !tmp.empty()) {
        return tmp / "argo-cache";
    }
    return std::filesystem::path(".cache") / "argo";
#else
    if (const char* xdg = std::getenv("XDG_CACHE_HOME"); xdg != nullptr && xdg[0] != '\0') {
        return std::filesystem::path(xdg) / "argo";
    }
    if (const char* home = std::getenv("HOME"); home != nullptr && home[0] != '\0') {
        return std::filesystem::path(home) / ".cache" / "argo";
    }
    return std::filesystem::path(".cache") / "argo";
#endif
}

[[nodiscard]] CacheDirStats scan_cache_subdir(std::string_view name,
                                              const std::filesystem::path& dir) {
    CacheDirStats stats;
    stats.name = std::string(name);
    stats.path = dir;

    const auto is_dir = argo::fs::is_directory(dir);
    if (!is_dir || !*is_dir) {
        stats.exists = false;
        return stats;
    }
    stats.exists = true;

    std::error_code ec;
    for (std::filesystem::recursive_directory_iterator it(dir, ec), end; it != end && !ec;
         it.increment(ec)) {
        std::error_code entry_ec;
        if (!it->is_regular_file(entry_ec) || entry_ec) {
            continue;
        }
        const auto sz = it->file_size(entry_ec);
        if (!entry_ec) {
            ++stats.file_count;
            stats.total_bytes += sz;
        }
    }
    return stats;
}

[[nodiscard]] std::string_view status_label(DoctorStatus status) noexcept {
    switch (status) {
    case DoctorStatus::Ok:
        return "OK";
    case DoctorStatus::Warn:
        return "WARN";
    case DoctorStatus::Missing:
        return "MISSING";
    }
    return "UNKNOWN";
}

[[nodiscard]] std::string json_escape_string(std::string_view text) {
    constexpr std::string_view kHex = "0123456789abcdef";
    std::string out;
    out.reserve(text.size() + 2);
    out.push_back('"');
    for (const char c : text) {
        const auto byte = static_cast<unsigned char>(c);
        switch (c) {
        case '"':
            out += R"(\")";
            break;
        case '\\':
            out += R"(\\)";
            break;
        case '\b':
            out += R"(\b)";
            break;
        case '\f':
            out += R"(\f)";
            break;
        case '\n':
            out += R"(\n)";
            break;
        case '\r':
            out += R"(\r)";
            break;
        case '\t':
            out += R"(\t)";
            break;
        default:
            if (byte < 0x20u) {
                out += R"(\u00)";
                out.push_back(kHex[(byte >> 4u) & 0x0fu]);
                out.push_back(kHex[byte & 0x0fu]);
            } else {
                out.push_back(c);
            }
            break;
        }
    }
    out.push_back('"');
    return out;
}

} // namespace

std::string format_byte_size(std::uintmax_t bytes) {
    constexpr double kKiB = 1024.0;
    constexpr double kMiB = 1024.0 * 1024.0;
    constexpr double kGiB = 1024.0 * 1024.0 * 1024.0;
    const double d = static_cast<double>(bytes);
    if (bytes >= static_cast<std::uintmax_t>(kGiB)) {
        return std::format("{:.2f} GiB", d / kGiB);
    }
    if (bytes >= static_cast<std::uintmax_t>(kMiB)) {
        return std::format("{:.2f} MiB", d / kMiB);
    }
    if (bytes >= static_cast<std::uintmax_t>(kKiB)) {
        return std::format("{:.1f} KiB", d / kKiB);
    }
    return std::format("{} B", bytes);
}

std::optional<int> parse_gcc_major_version(std::string_view version_line) noexcept {
    auto parse_leading_major = [](std::string_view s) noexcept -> std::optional<int> {
        while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) {
            s.remove_prefix(1);
        }
        if (s.empty() || s.front() < '0' || s.front() > '9') {
            return std::nullopt;
        }
        int major = 0;
        const char* const begin = s.data();
        const char* const end = s.data() + s.size();
        const auto [ptr, ec] = std::from_chars(begin, end, major);
        if (ec != std::errc{} || ptr == begin || major <= 0) {
            return std::nullopt;
        }
        return major;
    };

    // Standard GNU `g++ --version` format: `<prog> (<pkgversion>) <major>.<minor>.<patch>...`.
    if (const std::size_t open = version_line.find('('); open != std::string_view::npos) {
        int depth = 0;
        for (std::size_t i = open; i < version_line.size(); ++i) {
            if (version_line[i] == '(') {
                ++depth;
            } else if (version_line[i] == ')') {
                --depth;
                if (depth == 0) {
                    if (auto ver = parse_leading_major(version_line.substr(i + 1))) {
                        return ver;
                    }
                    break;
                }
            }
        }
    }

    // Fallback 1: look for a dotted version token `<digits>.<digits>` separated by whitespace.
    std::size_t pos = 0;
    while (pos < version_line.size()) {
        while (pos < version_line.size() &&
               (version_line[pos] == ' ' || version_line[pos] == '\t')) {
            ++pos;
        }
        const std::size_t start = pos;
        while (pos < version_line.size() && version_line[pos] != ' ' && version_line[pos] != '\t') {
            ++pos;
        }
        const std::string_view tok = version_line.substr(start, pos - start);
        const std::size_t dot = tok.find('.');
        if (dot != std::string_view::npos && dot > 0 && dot + 1 < tok.size() &&
            tok[dot + 1] >= '0' && tok[dot + 1] <= '9') {
            const std::string_view before_dot = tok.substr(0, dot);
            if (std::ranges::all_of(before_dot, [](char c) { return c >= '0' && c <= '9'; })) {
                if (auto ver = parse_leading_major(before_dot)) {
                    return ver;
                }
            }
        }
    }

    // Fallback 2: versioned binary prefix such as `g++-16`.
    const std::size_t first_sp = version_line.find_first_of(" \t");
    const std::string_view first_tok =
        (first_sp == std::string_view::npos) ? version_line : version_line.substr(0, first_sp);
    if (const std::size_t dash = first_tok.rfind('-'); dash != std::string_view::npos) {
        const std::string_view suffix = first_tok.substr(dash + 1);
        int major = 0;
        const auto [ptr, ec] =
            std::from_chars(suffix.data(), suffix.data() + suffix.size(), major);
        if (ec == std::errc{} && ptr == suffix.data() + suffix.size() && major > 0) {
            return major;
        }
    }

    return std::nullopt;
}

std::optional<int> parse_std_cc_major_version(std::string_view std_cc_path) noexcept {
    auto is_sep = [](char c) noexcept { return c == '/' || c == '\\'; };
    std::size_t ver_start = std::string_view::npos;
    for (std::size_t i = 0; i + 4 < std_cc_path.size(); ++i) {
        if (is_sep(std_cc_path[i]) && std_cc_path[i + 1] == 'c' && std_cc_path[i + 2] == '+' &&
            std_cc_path[i + 3] == '+' && is_sep(std_cc_path[i + 4])) {
            ver_start = i + 5;
            break;
        }
    }
    if (ver_start == std::string_view::npos) {
        return std::nullopt;
    }
    const std::string_view rest = std_cc_path.substr(ver_start);
    if (rest.empty() || rest.front() < '0' || rest.front() > '9') {
        return std::nullopt;
    }
    int major = 0;
    const char* const begin = rest.data();
    const char* const end = rest.data() + rest.size();
    const auto [ptr, ec] = std::from_chars(begin, end, major);
    if (ec != std::errc{} || ptr == begin || major <= 0) {
        return std::nullopt;
    }
    if (ptr != end && !is_sep(*ptr) && *ptr != '.') {
        return std::nullopt;
    }
    return major;
}

DoctorCheck evaluate_std_cc_check(const std::optional<std::filesystem::path>& std_cc,
                                  std::optional<int> gcc_major, bool has_gcc, bool has_std_cppm) {
    if (std_cc) {
        const std::string path_str = std_cc->string();
        const auto std_cc_major = parse_std_cc_major_version(path_str);
        if (has_gcc && gcc_major && std_cc_major && *gcc_major != *std_cc_major) {
            return DoctorCheck{
                "std.cc",
                DoctorStatus::Warn,
                std::format("{} (version mismatch: g++ is v{}, std.cc is v{})", path_str,
                            *gcc_major, *std_cc_major),
                std::format("install libstdc++-{}-dev so --toolchain gcc matches g++-{}",
                            *gcc_major, *gcc_major),
            };
        }
        return DoctorCheck{
            "std.cc",
            DoctorStatus::Ok,
            path_str,
            {},
        };
    }

    const std::string hint =
        gcc_major ? std::format("install libstdc++-{}-dev for GCC `import std;` support",
                                *gcc_major)
                  : std::string("install libstdc++-15-dev for GCC `import std;` support");
    return DoctorCheck{
        "std.cc",
        (has_gcc && !has_std_cppm) ? DoctorStatus::Missing : DoctorStatus::Warn,
        "libstdc++ bits/std.cc not found",
        hint,
    };
}

DoctorCheck evaluate_cache_check(const std::filesystem::path& cache_root, bool root_exists,
                                 std::size_t total_files, std::uintmax_t total_bytes,
                                 std::uintmax_t std_cache_bytes,
                                 std::uintmax_t std_threshold_bytes) {
    std::string hint;
    if (std_cache_bytes >= std_threshold_bytes) {
        hint = std::format(
            "std/ BMI cache is {} (>= {}); run 'argo clean --std-cache' (or 'argo clean --cache') "
            "to reclaim space",
            format_byte_size(std_cache_bytes), format_byte_size(std_threshold_bytes));
    }
    return DoctorCheck{
        "cache",
        DoctorStatus::Ok,
        std::format("{} ({}, {} files, {})", cache_root.string(),
                    root_exists ? "present" : "not created yet", total_files,
                    format_byte_size(total_bytes)),
        std::move(hint),
    };
}

DoctorCheck evaluate_msvc_asan_check(const std::optional<std::filesystem::path>& asan_runtime) {
    if (asan_runtime && !asan_runtime->empty()) {
        return DoctorCheck{
            "msvc-asan",
            DoctorStatus::Ok,
            asan_runtime->string(),
            {},
        };
    }
    return DoctorCheck{
        "msvc-asan",
        DoctorStatus::Warn,
        "not installed (install Visual Studio 'C++ AddressSanitizer' component or use "
        "'argo irim --toolchain clang-cl')",
        {},
    };
}

DoctorReport run_doctor(argo::process::ProcessRunner& runner,
                        const std::optional<std::filesystem::path>& cache_root_override,
                        std::uintmax_t std_cache_hint_threshold_bytes) {
    DoctorReport report;

#ifdef _WIN32
    const auto vs_env = argo::toolchain::discover_vs_env(runner);
    const std::filesystem::path vs_dir = vs_env ? vs_env->install_dir : std::filesystem::path{};
    const std::map<std::string, std::string> empty_env;
    const auto& vs_overrides = vs_env ? vs_env->env_overrides : empty_env;
    const auto llvm = argo::toolchain::discover_windows_llvm_tools(vs_dir);

    constexpr std::array<std::string_view, 0> kNoArgs{};
    constexpr std::array<std::string_view, 1> kVersionArg{"--version"};
    constexpr std::array<std::string_view, 1> kHelpArg{"/help"};

    auto make_cands = [](const std::filesystem::path& discovered, std::string_view exe_name,
                         std::string_view bare_name = {}) {
        std::vector<std::string> out;
        if (!discovered.empty()) {
            out.push_back(discovered.string());
        }
        if (!exe_name.empty()) {
            out.emplace_back(exe_name);
        }
        if (!bare_name.empty()) {
            out.emplace_back(bare_name);
        }
        return out;
    };

    const auto cl_hit = probe_win_tool(
        runner, make_cands(vs_env ? vs_env->cl_exe : std::filesystem::path{}, "cl.exe"), kNoArgs,
        vs_overrides, /*allow_nonzero_with_banner=*/false);
    const auto link_hit = probe_win_tool(
        runner, make_cands(vs_env ? vs_env->link_exe : std::filesystem::path{}, "link.exe"),
        kNoArgs, vs_overrides, /*allow_nonzero_with_banner=*/true);
    const auto lib_hit = probe_win_tool(
        runner, make_cands(vs_env ? vs_env->lib_exe : std::filesystem::path{}, "lib.exe"), kNoArgs,
        vs_overrides, /*allow_nonzero_with_banner=*/true);

    const auto clang_hit = probe_win_tool(
        runner, make_cands(llvm.clangxx_exe, "clang++.exe", "clang++"), kVersionArg);
    const auto clang_cl_hit = probe_win_tool(
        runner, make_cands(llvm.clang_cl_exe, "clang-cl.exe", "clang-cl"), kVersionArg);
    const auto lld_link_hit = probe_win_tool(
        runner, make_cands(llvm.lld_link_exe, "lld-link.exe", "lld-link"), kVersionArg);
    const auto llvm_lib_hit =
        probe_win_tool(runner, make_cands(llvm.llvm_lib_exe, "llvm-lib.exe", "llvm-lib"), kHelpArg);

    const bool has_any_compiler =
        cl_hit.has_value() || clang_hit.has_value() || clang_cl_hit.has_value();

    // 1. Native MSVC compiler (`cl.exe`)
    if (cl_hit) {
        report.checks.push_back(DoctorCheck{
            "cl.exe",
            DoctorStatus::Ok,
            std::format("{} ({})", cl_hit->binary, cl_hit->version_line),
            {},
        });
    } else {
        report.checks.push_back(DoctorCheck{
            "cl.exe",
            has_any_compiler ? DoctorStatus::Warn : DoctorStatus::Missing,
            "not found",
            "install Visual Studio / Build Tools ('Desktop development with C++') for native MSVC",
        });
    }

    // 2. MSVC linker (`link.exe`)
    if (link_hit) {
        report.checks.push_back(DoctorCheck{
            "link.exe",
            DoctorStatus::Ok,
            std::format("{} ({})", link_hit->binary, link_hit->version_line),
            {},
        });
    } else {
        report.checks.push_back(DoctorCheck{
            "link.exe",
            (cl_hit && !lld_link_hit) ? DoctorStatus::Missing : DoctorStatus::Warn,
            "not found",
            "install Visual Studio C++ build tools (`link.exe`) or LLVM (`lld-link.exe`)",
        });
    }

    // 3. MSVC archiver (`lib.exe`)
    if (lib_hit) {
        report.checks.push_back(DoctorCheck{
            "lib.exe",
            DoctorStatus::Ok,
            std::format("{} ({})", lib_hit->binary, lib_hit->version_line),
            {},
        });
    } else {
        report.checks.push_back(DoctorCheck{
            "lib.exe",
            (cl_hit && !llvm_lib_hit) ? DoctorStatus::Missing : DoctorStatus::Warn,
            "not found",
            "install Visual Studio C++ build tools (`lib.exe`) or LLVM (`llvm-lib.exe`)",
        });
    }

    // 4. MSVC STL C++23 module source (`std.ixx`)
    const bool has_std_ixx =
        vs_env && !vs_env->std_ixx.empty() && argo::fs::exists(vs_env->std_ixx).value_or(false);
    if (has_std_ixx) {
        report.checks.push_back(DoctorCheck{
            "std.ixx",
            DoctorStatus::Ok,
            vs_env->std_ixx.string(),
            {},
        });
    } else {
        report.checks.push_back(DoctorCheck{
            "std.ixx",
            has_any_compiler ? DoctorStatus::Missing : DoctorStatus::Warn,
            "MSVC STL std.ixx not found",
            "install Visual Studio C++23 standard library modules (std.ixx) for `import std;`",
        });
    }

    // 5. Visual Studio / Windows SDK environment (`vs_env`)
    if (vs_env) {
        const std::string_view env_mode =
            vs_env->env_overrides.empty() ? "active Developer Shell" : "cached/discovered vs_env";
        const std::string sdk_summary = lookup_windows_sdk_summary(*vs_env);
        std::string detail;
        if (!vs_env->install_dir.empty()) {
            detail = vs_env->install_dir.string();
        } else {
            detail = "Visual Studio";
        }
        if (!vs_env->msvc_version.empty()) {
            detail += std::format(" (MSVC {})", vs_env->msvc_version);
        }
        detail += std::format(" [{}]", env_mode);
        if (!sdk_summary.empty()) {
            detail += " | " + sdk_summary;
        }
        report.checks.push_back(DoctorCheck{
            "vs-env",
            cl_hit ? DoctorStatus::Ok : DoctorStatus::Warn,
            std::move(detail),
            cl_hit ? std::string{}
                   : std::string("Visual Studio detected on disk, but cl.exe could not be executed"),
        });
    } else {
        report.checks.push_back(DoctorCheck{
            "vs-env",
            has_any_compiler ? DoctorStatus::Warn : DoctorStatus::Missing,
            vs_env.error(),
            "install Visual Studio / Build Tools with Windows SDK or launch a Developer Prompt",
        });
    }

    // 5b. Optional MSVC AddressSanitizer runtime (`msvc-asan`)
    if (cl_hit) {
        const auto asan_rt =
            vs_env ? argo::toolchain::find_msvc_asan_runtime(*vs_env) : std::nullopt;
        report.checks.push_back(evaluate_msvc_asan_check(asan_rt));
    }

    // 6. Windows Clang (`clang++.exe`, MSVC ABI)
    if (clang_hit) {
        report.checks.push_back(DoctorCheck{
            "clang++",
            DoctorStatus::Ok,
            std::format("{} ({})", clang_hit->binary, clang_hit->version_line),
            {},
        });
    } else {
        report.checks.push_back(DoctorCheck{
            "clang++",
            has_any_compiler ? DoctorStatus::Warn : DoctorStatus::Missing,
            "not found",
            "install LLVM for Windows or Visual Studio C++ Clang tools for `--toolchain clang`",
        });
    }

    // 7. Windows Clang-cl (`clang-cl.exe`)
    if (clang_cl_hit) {
        report.checks.push_back(DoctorCheck{
            "clang-cl",
            DoctorStatus::Ok,
            std::format("{} ({})", clang_cl_hit->binary, clang_cl_hit->version_line),
            {},
        });
    } else {
        report.checks.push_back(DoctorCheck{
            "clang-cl",
            DoctorStatus::Warn,
            "not found",
            "install LLVM for Windows or Visual Studio C++ Clang tools for `--toolchain clang-cl`",
        });
    }

    // 8. LLVM linker (`lld-link.exe`)
    if (lld_link_hit) {
        report.checks.push_back(DoctorCheck{
            "lld-link",
            DoctorStatus::Ok,
            std::format("{} ({})", lld_link_hit->binary, lld_link_hit->version_line),
            {},
        });
    } else {
        report.checks.push_back(DoctorCheck{
            "lld-link",
            DoctorStatus::Warn,
            "not found",
            "install LLVM (`lld-link.exe`) for fast Windows linking with Clang/Clang-cl",
        });
    }

    // 9. LLVM archiver (`llvm-lib.exe`)
    if (llvm_lib_hit) {
        report.checks.push_back(DoctorCheck{
            "llvm-lib",
            DoctorStatus::Ok,
            std::format("{} ({})", llvm_lib_hit->binary, llvm_lib_hit->version_line),
            {},
        });
    } else {
        report.checks.push_back(DoctorCheck{
            "llvm-lib",
            DoctorStatus::Warn,
            "not found",
            "install LLVM (`llvm-lib.exe`) for Clang/Clang-cl static library archiving",
        });
    }

    // 10. clang-scan-deps (`clang-scan-deps.exe`)
    if (const auto hit = probe_win_tool(
            runner, make_cands(llvm.clang_scan_deps_exe, "clang-scan-deps.exe", "clang-scan-deps"),
            kVersionArg)) {
        report.checks.push_back(DoctorCheck{
            "clang-scan-deps",
            DoctorStatus::Ok,
            std::format("{} ({})", hit->binary, hit->version_line),
            {},
        });
    } else {
        report.checks.push_back(DoctorCheck{
            "clang-scan-deps",
            DoctorStatus::Warn,
            "not found",
            "install LLVM (`clang-scan-deps.exe`) for Clang P1689R5 module scanning",
        });
    }

    // 11. clangd (`clangd.exe`) with major-version parity check against `clang++`
    {
        const auto clangd_path = argo::toolchain::discover_windows_llvm_tool("clangd", vs_dir);
        if (const auto hit = probe_win_tool(
                runner, make_cands(clangd_path.value_or(std::filesystem::path{}), "clangd.exe",
                                   "clangd"),
                kVersionArg)) {
            const std::string detail = std::format("{} ({})", hit->binary, hit->version_line);
            const auto clangd_major = parse_major_version(hit->version_line);
            const auto clang_major =
                clang_hit ? parse_major_version(clang_hit->version_line) : std::nullopt;
            if (clangd_major && clang_major && *clangd_major != *clang_major) {
                report.checks.push_back(DoctorCheck{
                    "clangd",
                    DoctorStatus::Warn,
                    detail,
                    std::format("clangd major version {} differs from clang++ {}; align LLVM "
                                "versions so C++23 BMIs load cleanly in your IDE",
                                *clangd_major, *clang_major),
                });
            } else {
                report.checks.push_back(DoctorCheck{
                    "clangd",
                    DoctorStatus::Ok,
                    detail,
                    {},
                });
            }
        } else {
            report.checks.push_back(DoctorCheck{
                "clangd",
                DoctorStatus::Warn,
                "not found",
                "install LLVM (`clangd.exe`) for C++23 module IDE/LSP support",
            });
        }
    }

    // 12-14. LLVM developer tools (`clang-format`, `clang-tidy`, `llvm-profdata`)
    {
        struct WinLlvmOptionalSpec {
            std::string_view name;
            std::string_view exe;
            std::filesystem::path discovered;
            std::string_view hint;
        };
        const std::array<WinLlvmOptionalSpec, 3> kLlvmTools = {{
            {"clang-format", "clang-format.exe",
             argo::toolchain::discover_windows_llvm_tool("clang-format", vs_dir)
                 .value_or(std::filesystem::path{}),
             "install LLVM (`clang-format.exe`) for `argo fmt`"},
            {"clang-tidy", "clang-tidy.exe",
             argo::toolchain::discover_windows_llvm_tool("clang-tidy", vs_dir)
                 .value_or(std::filesystem::path{}),
             "install LLVM (`clang-tidy.exe`) for `argo clippy` and `argo fix`"},
            {"llvm-profdata", "llvm-profdata.exe", llvm.llvm_profdata_exe,
             "install LLVM (`llvm-profdata.exe`) for Clang PGO profile merging (`--pgo-use`)"},
        }};
        for (const auto& tool : kLlvmTools) {
            if (const auto hit = probe_win_tool(
                    runner, make_cands(tool.discovered, tool.exe, tool.name), kVersionArg)) {
                report.checks.push_back(DoctorCheck{
                    std::string(tool.name),
                    DoctorStatus::Ok,
                    std::format("{} ({})", hit->binary, hit->version_line),
                    {},
                });
            } else {
                report.checks.push_back(DoctorCheck{
                    std::string(tool.name),
                    DoctorStatus::Warn,
                    "not found",
                    std::string(tool.hint),
                });
            }
        }
    }

    // 15-20. Windows system tools (`git`, `tar` [bsdtar], `curl`, `pkg-config`, `xrepo`, `sccache`)
    {
        struct WinSystemToolSpec {
            std::string_view name;
            std::array<std::string_view, 3> candidates;
            std::string_view hint;
        };
        constexpr std::array<WinSystemToolSpec, 6> kSystemTools = {{
            {"git", {"git.exe", "git", ""},
             "install Git for Windows for Git dependencies and `argo fix` dirty-tree checks"},
            {"tar", {"tar.exe", R"(C:\Windows\System32\tar.exe)", "tar"},
             "Windows 10/11 includes bsdtar at System32\\tar.exe for verified registry extraction"},
            {"curl", {"curl.exe", R"(C:\Windows\System32\curl.exe)", "curl"},
             "Windows 10/11 includes curl at System32\\curl.exe for HTTP/sparse registry fetches"},
            {"pkg-config", {"pkg-config.exe", "pkg-config", ""},
             "install pkg-config (or pkgconf) for `[build].pkg_config` discovery"},
            {"xrepo", {"xrepo.exe", "xrepo", ""},
             "install xmake/xrepo for `[build].xrepo` C/C++ package discovery"},
            {"sccache", {"sccache.exe", "sccache", ""},
             "install sccache for optional `--wrapper sccache` caching"},
        }};
        for (const auto& tool : kSystemTools) {
            std::vector<std::string> cands;
            for (const std::string_view c : tool.candidates) {
                if (!c.empty()) {
                    cands.emplace_back(c);
                }
            }
            if (const auto hit = probe_win_tool(runner, cands, kVersionArg)) {
                report.checks.push_back(DoctorCheck{
                    std::string(tool.name),
                    DoctorStatus::Ok,
                    std::format("{} ({})", hit->binary, hit->version_line),
                    {},
                });
            } else {
                report.checks.push_back(DoctorCheck{
                    std::string(tool.name),
                    DoctorStatus::Warn,
                    "not found",
                    std::string(tool.hint),
                });
            }
        }
    }

    // 21. `%USERPROFILE%\.argo\bin` presence on `PATH`
    if (const auto bin_dir = resolve_windows_argo_bin_dir()) {
        if (is_dir_on_windows_path(*bin_dir)) {
            report.checks.push_back(DoctorCheck{
                "argo-bin",
                DoctorStatus::Ok,
                std::format("{} (on PATH)", bin_dir->string()),
                {},
            });
        } else {
            report.checks.push_back(DoctorCheck{
                "argo-bin",
                DoctorStatus::Warn,
                std::format("{} (not on PATH)", bin_dir->string()),
                std::format("add '{}' to PATH so binaries installed via `argo install` are directly "
                            "runnable",
                            bin_dir->string()),
            });
        }
    }

    // 22. Platform capability notes for Linux/LLVM-only features on Windows
    report.checks.push_back(DoctorCheck{
        "capabilities",
        DoctorStatus::Ok,
        "Windows native (MSVC/Clang/Clang-cl): ASan supported; TSan/LSan unavailable "
        "(Linux/macOS only)",
        "argo fuzz requires --toolchain clang or clang-cl (libFuzzer unavailable on MSVC); "
        "argo bloat per-symbol sizes require ELF/DWARF (PE/COFF section sizes supported)",
    });

    // Global cache directory breakdown (`std/`, `git/`, `registry/`, `cas/`, `vs_env/`)
    report.cache_root = resolve_doctor_cache_root(cache_root_override);
    constexpr std::array<std::string_view, 5> kCacheSubdirs = {
        "std", "git", "registry", "cas", "vs_env",
    };
    std::size_t total_cache_files = 0;
    std::uintmax_t total_cache_bytes = 0;
    std::uintmax_t std_cache_bytes = 0;
    for (const std::string_view sub : kCacheSubdirs) {
        auto stats = scan_cache_subdir(sub, report.cache_root / sub);
        total_cache_files += stats.file_count;
        total_cache_bytes += stats.total_bytes;
        if (sub == "std") {
            std_cache_bytes = stats.total_bytes;
        }
        report.cache_breakdown.push_back(std::move(stats));
    }

    const auto root_exists = argo::fs::is_directory(report.cache_root);
    report.checks.push_back(evaluate_cache_check(report.cache_root, root_exists && *root_exists,
                                                 total_cache_files, total_cache_bytes,
                                                 std_cache_bytes, std_cache_hint_threshold_bytes));
#else
    constexpr std::array<std::string_view, 5> kClangBins = {
        "clang++-22", "clang++-21", "clang++-20", "clang++-19", "clang++",
    };
    constexpr std::array<std::string_view, 3> kGccBins = {"g++-16", "g++-15", "g++"};
    constexpr std::array<std::string_view, 8> kStdCppmPaths = {
        "/usr/lib/llvm-22/share/libc++/v1/std.cppm",
        "/usr/lib/llvm-21/share/libc++/v1/std.cppm",
        "/usr/lib/llvm-20/share/libc++/v1/std.cppm",
        "/usr/lib/llvm-19/share/libc++/v1/std.cppm",
        "/usr/share/libc++/v1/std.cppm",
        "/usr/local/share/libc++/v1/std.cppm",
        "/opt/homebrew/opt/llvm/share/libc++/v1/std.cppm",
        "/usr/local/opt/llvm/share/libc++/v1/std.cppm",
    };
    constexpr std::array<std::string_view, 5> kStdCcPaths = {
        "/usr/include/c++/16/bits/std.cc",
        "/usr/local/include/c++/16/bits/std.cc",
        "/usr/include/c++/15/bits/std.cc",
        "/usr/local/include/c++/15/bits/std.cc",
        "/usr/include/c++/14/bits/std.cc",
    };

    const auto clang_hit = probe_first_tool(runner, kClangBins);
    const auto gcc_hit = probe_first_tool(runner, kGccBins);
    const auto gcc_major =
        gcc_hit ? parse_gcc_major_version(gcc_hit->version_line) : std::nullopt;
    const auto std_cppm = find_first_existing_file(kStdCppmPaths);
    const auto std_cc = find_std_cc_for_gcc(kStdCcPaths, gcc_major);

    const bool has_any_compiler = clang_hit.has_value() || gcc_hit.has_value();

    // 1. Clang++
    if (clang_hit) {
        report.checks.push_back(DoctorCheck{
            "clang++",
            DoctorStatus::Ok,
            std::format("{} ({})", clang_hit->binary, clang_hit->version_line),
            {},
        });
    } else {
        report.checks.push_back(DoctorCheck{
            "clang++",
            has_any_compiler ? DoctorStatus::Warn : DoctorStatus::Missing,
            "not found (tried clang++-22..19, clang++)",
            "install Clang 19+ for primary C++23 module builds",
        });
    }

    // 2. libc++ std.cppm
    if (std_cppm) {
        report.checks.push_back(DoctorCheck{
            "std.cppm",
            DoctorStatus::Ok,
            std_cppm->string(),
            {},
        });
    } else {
        report.checks.push_back(DoctorCheck{
            "std.cppm",
            (clang_hit && !std_cc) ? DoctorStatus::Missing : DoctorStatus::Warn,
            "libc++ std.cppm not found",
            "install libc++ modules (std.cppm) so Clang can precompile `import std;`",
        });
    }

    // 3. GCC++
    if (gcc_hit) {
        report.checks.push_back(DoctorCheck{
            "g++",
            DoctorStatus::Ok,
            std::format("{} ({})", gcc_hit->binary, gcc_hit->version_line),
            {},
        });
    } else {
        report.checks.push_back(DoctorCheck{
            "g++",
            has_any_compiler ? DoctorStatus::Warn : DoctorStatus::Missing,
            "not found (tried g++-16, g++-15, g++)",
            "install GCC 15+ (g++) for GCC C++23 module toolchain support",
        });
    }

    // 4. libstdc++ std.cc (with major-version parity check against g++)
    report.checks.push_back(
        evaluate_std_cc_check(std_cc, gcc_major, gcc_hit.has_value(), std_cppm.has_value()));

    // 5. Fast linker (mold / ld.lld)
    {
        constexpr std::array<std::string_view, 3> kLinkers = {"mold", "ld.lld", "ld.lld-21"};
        if (const auto hit = probe_first_tool(runner, kLinkers)) {
            report.checks.push_back(DoctorCheck{
                "fast-linker",
                DoctorStatus::Ok,
                std::format("{} ({})", hit->binary, hit->version_line),
                {},
            });
        } else {
            report.checks.push_back(DoctorCheck{
                "fast-linker",
                DoctorStatus::Warn,
                "neither mold nor ld.lld found (falling back to system ld)",
                "install mold or lld for faster linking",
            });
        }
    }

    // 6. Archiver (ar) - required for static library archives
    {
        constexpr std::array<std::string_view, 1> kAr = {"ar"};
        if (const auto hit = probe_first_tool(runner, kAr)) {
            report.checks.push_back(DoctorCheck{
                "ar",
                DoctorStatus::Ok,
                hit->version_line,
                {},
            });
        } else {
            report.checks.push_back(DoctorCheck{
                "ar",
                DoctorStatus::Missing,
                "ar archiver not found",
                "install binutils (`ar`) for static library builds",
            });
        }
    }

    // 7. clangd (C++23 module LSP with major-version parity check against clang++)
    {
        constexpr std::array<std::string_view, 2> kClangdBins = {"clangd-21", "clangd"};
        if (const auto hit = probe_first_tool(runner, kClangdBins)) {
            const std::string detail = std::format("{} ({})", hit->binary, hit->version_line);
            const auto clangd_major = parse_major_version(hit->version_line);
            const auto clang_major =
                clang_hit ? parse_major_version(clang_hit->version_line) : std::nullopt;
            if (clangd_major && clang_major && *clangd_major != *clang_major) {
                report.checks.push_back(DoctorCheck{
                    "clangd",
                    DoctorStatus::Warn,
                    detail,
                    std::format("clangd major version {} differs from clang++ {}; install "
                                "clangd-{} so C++23 .pcm BMIs load cleanly in your IDE",
                                *clangd_major, *clang_major, *clang_major),
                });
            } else {
                report.checks.push_back(DoctorCheck{
                    "clangd",
                    DoctorStatus::Ok,
                    detail,
                    {},
                });
            }
        } else {
            report.checks.push_back(DoctorCheck{
                "clangd",
                DoctorStatus::Warn,
                "not found (tried clangd-21, clangd)",
                "install clangd (LLVM) for C++23 module IDE/LSP support",
            });
        }
    }

    // 8-17. Companion developer tools
    struct OptionalToolSpec {
        std::string_view name;
        std::string_view primary;
        std::string_view fallback;
        std::string_view hint;
    };
    constexpr std::array<OptionalToolSpec, 10> kCompanionTools = {{
        {"clang-format", "clang-format-21", "clang-format",
         "install clang-format (LLVM) for `argo fmt`"},
        {"clang-tidy", "clang-tidy-21", "clang-tidy",
         "install clang-tidy (LLVM) for `argo clippy` and `argo fix`"},
        {"clang-scan-deps", "clang-scan-deps-21", "clang-scan-deps",
         "install clang-scan-deps (LLVM) for P1689R5 preprocessor-aware module scanning"},
        {"llvm-profdata", "llvm-profdata-21", "llvm-profdata",
         "install LLVM (llvm-profdata) for Clang PGO profile merging (`--pgo-use`)"},
        {"pkg-config", "pkg-config", "", "install pkg-config for `[system-deps]` discovery"},
        {"git", "git", "", "install git for Git dependencies and `argo fix` dirty-tree checks"},
        {"tar", "tar", "", "install tar for registry archive packaging and extraction"},
        {"gzip", "gzip", "", "install gzip for registry archive compression"},
        {"curl", "curl", "", "install curl for HTTP/sparse registry fetches"},
        {"sccache", "sccache", "", "install sccache for optional `--wrapper sccache` caching"},
    }};

    for (const auto& tool : kCompanionTools) {
        std::vector<std::string_view> cands;
        cands.push_back(tool.primary);
        if (!tool.fallback.empty()) {
            cands.push_back(tool.fallback);
        }
        if (const auto hit = probe_first_tool(runner, cands)) {
            report.checks.push_back(DoctorCheck{
                std::string(tool.name),
                DoctorStatus::Ok,
                std::format("{} ({})", hit->binary, hit->version_line),
                {},
            });
        } else {
            report.checks.push_back(DoctorCheck{
                std::string(tool.name),
                DoctorStatus::Warn,
                "not found",
                std::string(tool.hint),
            });
        }
    }

    // Global cache directory breakdown (`std/`, `git/`, `registry/`, `cas/`)
    report.cache_root = resolve_doctor_cache_root(cache_root_override);
    constexpr std::array<std::string_view, 4> kCacheSubdirs = {"std", "git", "registry", "cas"};
    std::size_t total_cache_files = 0;
    std::uintmax_t total_cache_bytes = 0;
    std::uintmax_t std_cache_bytes = 0;
    for (const std::string_view sub : kCacheSubdirs) {
        auto stats = scan_cache_subdir(sub, report.cache_root / sub);
        total_cache_files += stats.file_count;
        total_cache_bytes += stats.total_bytes;
        if (sub == "std") {
            std_cache_bytes = stats.total_bytes;
        }
        report.cache_breakdown.push_back(std::move(stats));
    }

    const auto root_exists = argo::fs::is_directory(report.cache_root);
    report.checks.push_back(evaluate_cache_check(report.cache_root, root_exists && *root_exists,
                                                 total_cache_files, total_cache_bytes,
                                                 std_cache_bytes, std_cache_hint_threshold_bytes));
#endif

    for (const auto& c : report.checks) {
        switch (c.status) {
        case DoctorStatus::Ok:
            ++report.ok_count;
            break;
        case DoctorStatus::Warn:
            ++report.warn_count;
            break;
        case DoctorStatus::Missing:
            ++report.missing_count;
            break;
        }
    }

    return report;
}

std::string format_doctor_report(const DoctorReport& report, bool use_ansi) {
    const std::string_view c_green = use_ansi ? "\x1b[32m" : "";
    const std::string_view c_yellow = use_ansi ? "\x1b[33m" : "";
    const std::string_view c_red = use_ansi ? "\x1b[31m" : "";
    const std::string_view c_bold = use_ansi ? "\x1b[1m" : "";
    const std::string_view c_dim = use_ansi ? "\x1b[2m" : "";
    const std::string_view c_reset = use_ansi ? "\x1b[0m" : "";

    std::string out;
    out += std::format("{}Argo Doctor Report{}\n", c_bold, c_reset);
    out += "------------------------------------------------------------\n";

    for (const auto& check : report.checks) {
        std::string_view color = c_green;
        if (check.status == DoctorStatus::Warn) {
            color = c_yellow;
        } else if (check.status == DoctorStatus::Missing) {
            color = c_red;
        }
        out += std::format("  [{}{:7}{}] {:<16} {}\n", color, status_label(check.status), c_reset,
                           check.name, check.detail);
        if (!check.hint.empty()) {
            out += std::format("             {}hint: {}{}\n", c_dim, check.hint, c_reset);
        }
    }

    out += "\n";
    out += std::format("{}Cache Breakdown ({}):{}\n", c_bold, report.cache_root.string(), c_reset);
    for (const auto& entry : report.cache_breakdown) {
        out += std::format("  {:<10} {:>6} files  {:>10}{}\n", entry.name + "/", entry.file_count,
                           format_byte_size(entry.total_bytes), entry.exists ? "" : "  (absent)");
    }

    out += "\n";
    out += std::format("Summary: {} ok, {} warn, {} missing\n", report.ok_count, report.warn_count,
                       report.missing_count);
    return out;
}

std::string format_doctor_json(const DoctorReport& report) {
    std::string out;
    out += "{\n";
    out += std::format("  \"healthy\": {},\n", report.is_healthy(false) ? "true" : "false");
    out += std::format("  \"ok_count\": {},\n", report.ok_count);
    out += std::format("  \"warn_count\": {},\n", report.warn_count);
    out += std::format("  \"missing_count\": {},\n", report.missing_count);
    out += std::format("  \"cache_root\": {},\n", json_escape_string(report.cache_root.string()));

    out += "  \"checks\": [\n";
    for (std::size_t i = 0; i < report.checks.size(); ++i) {
        const auto& c = report.checks[i];
        out += "    {\n";
        out += std::format("      \"name\": {},\n", json_escape_string(c.name));
        out += std::format("      \"status\": {},\n", json_escape_string(status_label(c.status)));
        out += std::format("      \"detail\": {},\n", json_escape_string(c.detail));
        out += std::format("      \"hint\": {}\n", json_escape_string(c.hint));
        out += (i + 1 < report.checks.size()) ? "    },\n" : "    }\n";
    }
    out += "  ],\n";

    out += "  \"cache_breakdown\": [\n";
    for (std::size_t i = 0; i < report.cache_breakdown.size(); ++i) {
        const auto& e = report.cache_breakdown[i];
        out += "    {\n";
        out += std::format("      \"name\": {},\n", json_escape_string(e.name));
        out += std::format("      \"path\": {},\n", json_escape_string(e.path.string()));
        out += std::format("      \"exists\": {},\n", e.exists ? "true" : "false");
        out += std::format("      \"file_count\": {},\n", e.file_count);
        out += std::format("      \"total_bytes\": {}\n", e.total_bytes);
        out += (i + 1 < report.cache_breakdown.size()) ? "    },\n" : "    }\n";
    }
    out += "  ]\n";
    out += "}\n";
    return out;
}

} // namespace argo::build
