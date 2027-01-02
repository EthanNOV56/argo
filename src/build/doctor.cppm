export module argo.build.doctor;

import std;
import argo.fs;
import argo.process;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.build.doctor`)
// Environment & toolchain diagnostics (`argo doctor`):
// - Probes C++23 compilers (`clang++-21`/`clang++`, `g++-16`/`g++-15`/`g++`), std module
//   sources (`std.cppm`, `bits/std.cc`), fast linkers (`mold`, `ld.lld`), `ar`,
//   companion developer tools (`clangd`, `clang-format`, `clang-tidy`, `clang-scan-deps`,
//   `llvm-profdata`, `pkg-config`, `git`, `tar`, `gzip`, `curl`, `sccache`).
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

// Evaluates the `std.cc` doctor check, emitting `DoctorStatus::Warn` when both
// `g++` and `std.cc` are present with differing major versions.
[[nodiscard]] DoctorCheck evaluate_std_cc_check(const std::optional<std::filesystem::path>& std_cc,
                                                std::optional<int> gcc_major, bool has_gcc,
                                                bool has_std_cppm);

// Probes host toolchain binaries, C++23 std module sources, companion tools,
// and global cache directory breakdown.
[[nodiscard]] DoctorReport
run_doctor(argo::process::ProcessRunner& runner,
           const std::optional<std::filesystem::path>& cache_root_override = std::nullopt);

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
    if (const char* xdg = std::getenv("XDG_CACHE_HOME"); xdg != nullptr && xdg[0] != '\0') {
        return std::filesystem::path(xdg) / "argo";
    }
    if (const char* home = std::getenv("HOME"); home != nullptr && home[0] != '\0') {
        return std::filesystem::path(home) / ".cache" / "argo";
    }
    return std::filesystem::path(".cache") / "argo";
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
    constexpr std::string_view kMarker = "/c++/";
    const std::size_t pos = std_cc_path.find(kMarker);
    if (pos == std::string_view::npos) {
        return std::nullopt;
    }
    const std::string_view rest = std_cc_path.substr(pos + kMarker.size());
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
    if (ptr != end && *ptr != '/' && *ptr != '.') {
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

DoctorReport run_doctor(argo::process::ProcessRunner& runner,
                        const std::optional<std::filesystem::path>& cache_root_override) {
    DoctorReport report;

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
    for (const std::string_view sub : kCacheSubdirs) {
        auto stats = scan_cache_subdir(sub, report.cache_root / sub);
        total_cache_files += stats.file_count;
        total_cache_bytes += stats.total_bytes;
        report.cache_breakdown.push_back(std::move(stats));
    }

    const auto root_exists = argo::fs::is_directory(report.cache_root);
    report.checks.push_back(DoctorCheck{
        "cache",
        DoctorStatus::Ok,
        std::format("{} ({}, {} files, {})", report.cache_root.string(),
                    (root_exists && *root_exists) ? "present" : "not created yet",
                    total_cache_files, format_byte_size(total_cache_bytes)),
        {},
    });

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
