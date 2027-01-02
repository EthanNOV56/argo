export module argo.build.ide;

import std;
import argo.fs;
import argo.process;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.build.ide`)
// IDE detection, clangd toolchain discovery, and non-destructive LSP setup
// (`.clangd`, `.zed/settings.json`, `.vscode/settings.json`,
// `.vscode/extensions.json`) for C++23 module projects.
// ---------------------------------------------------------------------------

export namespace argo::build::ide {

enum class IdeKind {
    Auto,
    Zed,
    VsCode,
    Clion,
    Neovim,
    Helix,
    None,
};

enum class DetectionSource {
    Explicit,
    EnvVar,
    ProjectMarker,
    HostFallback,
    None,
};

struct DetectedIde {
    IdeKind kind = IdeKind::None;
    std::string display_name = "none";
    DetectionSource source = DetectionSource::None;
    std::string evidence = {};
};

struct ClangdInfo {
    bool found = false;
    std::string binary = {};        // e.g. "clangd-21"
    std::string resolved_path = {}; // e.g. "/usr/bin/clangd-21" or binary if unresolved
    std::string version_line = {};
    std::optional<int> major_version = std::nullopt;
    std::optional<int> clang_major_version = std::nullopt;
    bool version_matches = true;    // true if both known & equal, or clang version unknown
};

struct IdeSetupOptions {
    IdeKind ide = IdeKind::Auto;
    bool force = false;
};

struct IdeSetupReport {
    DetectedIde detected = {};
    ClangdInfo clangd = {};
    std::vector<std::filesystem::path> written_files = {};
    std::vector<std::filesystem::path> preserved_files = {};
    std::vector<std::string> notes = {};
};

// Parses a CLI/env IDE selector (case-insensitive):
// auto, zed, vscode/code/cursor/windsurf/antigravity, clion/jetbrains,
// nvim/neovim, helix/hx, none.
[[nodiscard]] std::expected<IdeKind, std::string> parse_ide_kind(std::string_view raw);

// Returns the canonical lowercase name for an `IdeKind`.
[[nodiscard]] std::string_view ide_kind_name(IdeKind kind) noexcept;

// Extracts the LLVM/Clang/clangd major version integer from a `--version` line.
[[nodiscard]] std::optional<int> parse_llvm_major_version(std::string_view version_line) noexcept;

// Detects the active or workspace IDE using (in priority order):
// 1. `ARGO_IDE` env var
// 2. Active IDE terminal env vars
// 3. Project/workspace markers (`.zed`, `.vscode`, `.idea`) up to 2 ancestor dirs
// 4. Unambiguous host config fallback (`$XDG_CONFIG_HOME` / `$HOME/.config`)
// When `env_override != nullptr`, reads exclusively from `*env_override` and never
// invokes `std::getenv`, keeping detection 100% deterministic in tests.
[[nodiscard]] DetectedIde
detect_ide(const std::filesystem::path& project_dir,
           const std::map<std::string, std::string, std::less<>>* env_override = nullptr);

// Probes host `clang++` and matching `clangd` binaries via `runner`.
[[nodiscard]] ClangdInfo discover_clangd(argo::process::ProcessRunner& runner);

// Writes universal `.clangd` and IDE-specific LSP configuration files for
// `project_dir`, preserving existing files unless `opts.force == true`.
[[nodiscard]] std::expected<IdeSetupReport, std::string>
setup_ide_lsp(const std::filesystem::path& project_dir, const IdeSetupOptions& opts,
              argo::process::ProcessRunner& runner,
              const std::map<std::string, std::string, std::less<>>* env_override = nullptr);

} // namespace argo::build::ide

// ---------------------------------------------------------------------------
// Implementations
// ---------------------------------------------------------------------------

namespace argo::build::ide {

namespace {

[[nodiscard]] constexpr bool is_ascii_digit(char c) noexcept {
    return c >= '0' && c <= '9';
}

[[nodiscard]] constexpr char ascii_lower_char(char c) noexcept {
    if (c >= 'A' && c <= 'Z') {
        return static_cast<char>(c - 'A' + 'a');
    }
    return c;
}

[[nodiscard]] std::string ascii_to_lower(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (const char c : text) {
        out.push_back(ascii_lower_char(c));
    }
    return out;
}

[[nodiscard]] std::string_view trim_ascii_ws(std::string_view text) noexcept {
    while (!text.empty() &&
           (text.front() == ' ' || text.front() == '\t' || text.front() == '\r' ||
            text.front() == '\n')) {
        text.remove_prefix(1);
    }
    while (!text.empty() &&
           (text.back() == ' ' || text.back() == '\t' || text.back() == '\r' ||
            text.back() == '\n')) {
        text.remove_suffix(1);
    }
    return text;
}

[[nodiscard]] std::string trim_first_line(std::string_view text) {
    const std::size_t nl = text.find('\n');
    const std::string_view line = (nl == std::string_view::npos) ? text : text.substr(0, nl);
    return std::string(trim_ascii_ws(line));
}

[[nodiscard]] std::string_view ide_display_name(IdeKind kind) noexcept {
    switch (kind) {
    case IdeKind::Auto:
        return "auto";
    case IdeKind::Zed:
        return "Zed";
    case IdeKind::VsCode:
        return "VS Code";
    case IdeKind::Clion:
        return "CLion";
    case IdeKind::Neovim:
        return "Neovim";
    case IdeKind::Helix:
        return "Helix";
    case IdeKind::None:
        return "none";
    }
    return "none";
}

[[nodiscard]] std::string_view display_name_for_raw_selector(std::string_view raw_lower,
                                                             IdeKind kind) noexcept {
    if (raw_lower == "cursor") {
        return "Cursor";
    }
    if (raw_lower == "windsurf") {
        return "Windsurf";
    }
    if (raw_lower == "antigravity") {
        return "Antigravity";
    }
    return ide_display_name(kind);
}

[[nodiscard]] std::optional<std::string>
get_env_var(std::string_view name,
            const std::map<std::string, std::string, std::less<>>* env_override) {
    if (env_override != nullptr) {
        const auto it = env_override->find(name);
        if (it == env_override->end() || it->second.empty()) {
            return std::nullopt;
        }
        return it->second;
    }
    const std::string key(name);
    const char* val = std::getenv(key.c_str());
    if (val == nullptr || val[0] == '\0') {
        return std::nullopt;
    }
    return std::string(val);
}

[[nodiscard]] bool is_existing_dir(const std::filesystem::path& path) {
    const auto res = argo::fs::is_directory(path);
    return res.has_value() && *res;
}

[[nodiscard]] bool is_vscode_host_config_dir(const std::filesystem::path& path,
                                             std::string_view dir_name) {
    if (!is_existing_dir(path)) {
        return false;
    }
    if (dir_name == "Antigravity") {
        // Antigravity Desktop/CLI creates `%APPDATA%\Antigravity` (with `app_storage.json`,
        // `bin`, `Cache`, etc.) without a VS Code `User/` profile directory. Avoid mistaking
        // that non-IDE app directory for an installed VS Code-based Antigravity IDE.
        if (is_existing_dir(path / "User")) {
            return true;
        }
        std::error_code ec;
        const auto it = std::filesystem::directory_iterator(path, ec);
        if (!ec && it != std::filesystem::directory_iterator{}) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] std::optional<int> parse_positive_int(std::string_view digits) noexcept {
    if (digits.empty()) {
        return std::nullopt;
    }
    int value = 0;
    const char* begin = digits.data();
    const char* end = digits.data() + digits.size();
    const auto res = std::from_chars(begin, end, value);
    if (res.ec != std::errc{} || res.ptr != end || value <= 0) {
        return std::nullopt;
    }
    return value;
}

[[nodiscard]] bool icase_starts_with(std::string_view haystack, std::size_t pos,
                                     std::string_view needle) noexcept {
    if (pos + needle.size() > haystack.size()) {
        return false;
    }
    for (std::size_t i = 0; i < needle.size(); ++i) {
        if (ascii_lower_char(haystack[pos + i]) != ascii_lower_char(needle[i])) {
            return false;
        }
    }
    return true;
}

void push_unique(std::vector<std::string>& list, std::string candidate) {
    if (std::ranges::find(list, candidate) == list.end()) {
        list.push_back(std::move(candidate));
    }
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

[[nodiscard]] std::expected<void, std::string>
write_or_preserve_file(const std::filesystem::path& path, std::string_view content, bool force,
                       IdeSetupReport& report) {
    const auto ex = argo::fs::exists(path);
    if (!ex) {
        return std::unexpected(ex.error());
    }
    if (*ex && !force) {
        report.preserved_files.push_back(path);
        return {};
    }
    if (const auto parent = path.parent_path(); !parent.empty()) {
        if (auto dir_res = argo::fs::create_directories(parent); !dir_res) {
            return std::unexpected(dir_res.error());
        }
    }
    if (auto write_res = argo::fs::write_text_file(path, content); !write_res) {
        return std::unexpected(write_res.error());
    }
    report.written_files.push_back(path);
    return {};
}

} // namespace

std::expected<IdeKind, std::string> parse_ide_kind(std::string_view raw) {
    const std::string lower = ascii_to_lower(trim_ascii_ws(raw));
    if (lower == "auto") {
        return IdeKind::Auto;
    }
    if (lower == "zed") {
        return IdeKind::Zed;
    }
    if (lower == "vscode" || lower == "code" || lower == "cursor" || lower == "windsurf" ||
        lower == "antigravity") {
        return IdeKind::VsCode;
    }
    if (lower == "clion" || lower == "jetbrains") {
        return IdeKind::Clion;
    }
    if (lower == "nvim" || lower == "neovim") {
        return IdeKind::Neovim;
    }
    if (lower == "helix" || lower == "hx") {
        return IdeKind::Helix;
    }
    if (lower == "none") {
        return IdeKind::None;
    }
    return std::unexpected(std::format(
        "unknown IDE '{}'; expected one of: auto, zed, vscode, clion, neovim, helix, none", raw));
}

std::string_view ide_kind_name(IdeKind kind) noexcept {
    switch (kind) {
    case IdeKind::Auto:
        return "auto";
    case IdeKind::Zed:
        return "zed";
    case IdeKind::VsCode:
        return "vscode";
    case IdeKind::Clion:
        return "clion";
    case IdeKind::Neovim:
        return "neovim";
    case IdeKind::Helix:
        return "helix";
    case IdeKind::None:
        return "none";
    }
    return "none";
}

std::optional<int> parse_llvm_major_version(std::string_view version_line) noexcept {
    constexpr std::string_view kVersionTag = "version ";

    // 1. Primary heuristic: "version " followed by major digits.
    for (std::size_t i = 0; i + kVersionTag.size() < version_line.size(); ++i) {
        if (!icase_starts_with(version_line, i, kVersionTag)) {
            continue;
        }
        std::size_t pos = i + kVersionTag.size();
        while (pos < version_line.size() && version_line[pos] == ' ') {
            ++pos;
        }
        const std::size_t digits_start = pos;
        while (pos < version_line.size() && is_ascii_digit(version_line[pos])) {
            ++pos;
        }
        if (pos > digits_start) {
            if (const auto parsed =
                    parse_positive_int(version_line.substr(digits_start, pos - digits_start))) {
                return parsed;
            }
        }
    }

    // 2. Fallback heuristic: first "<digits>.<digits>" token.
    std::size_t idx = 0;
    while (idx < version_line.size()) {
        if (!is_ascii_digit(version_line[idx])) {
            ++idx;
            continue;
        }
        const std::size_t major_start = idx;
        while (idx < version_line.size() && is_ascii_digit(version_line[idx])) {
            ++idx;
        }
        const std::size_t major_end = idx;
        if (idx + 1 < version_line.size() && version_line[idx] == '.' &&
            is_ascii_digit(version_line[idx + 1])) {
            if (const auto parsed =
                    parse_positive_int(version_line.substr(major_start, major_end - major_start))) {
                return parsed;
            }
        }
    }

    return std::nullopt;
}

DetectedIde detect_ide(const std::filesystem::path& project_dir,
                       const std::map<std::string, std::string, std::less<>>* env_override) {
    // (a) Explicit ARGO_IDE environment variable override.
    if (const auto argo_ide = get_env_var("ARGO_IDE", env_override)) {
        if (const auto parsed = parse_ide_kind(*argo_ide); parsed && *parsed != IdeKind::Auto) {
            const std::string lower = ascii_to_lower(trim_ascii_ws(*argo_ide));
            return DetectedIde{
                *parsed,
                std::string(display_name_for_raw_selector(lower, *parsed)),
                DetectionSource::EnvVar,
                std::format("ARGO_IDE={}", *argo_ide),
            };
        }
    }

    // (b) Active IDE terminal environment variables.
    const auto term_program = get_env_var("TERM_PROGRAM", env_override);
    const std::string term_program_lower =
        term_program ? ascii_to_lower(*term_program) : std::string{};

    if (get_env_var("ZED_TERM", env_override)) {
        return DetectedIde{IdeKind::Zed, "Zed", DetectionSource::EnvVar, "ZED_TERM"};
    }
    if (get_env_var("ZED_ENVIRONMENT", env_override)) {
        return DetectedIde{IdeKind::Zed, "Zed", DetectionSource::EnvVar, "ZED_ENVIRONMENT"};
    }
    if (term_program_lower == "zed") {
        return DetectedIde{IdeKind::Zed, "Zed", DetectionSource::EnvVar,
                           std::format("TERM_PROGRAM={}", *term_program)};
    }

    if (get_env_var("ANTIGRAVITY_AGENT", env_override)) {
        return DetectedIde{IdeKind::VsCode, "Antigravity", DetectionSource::EnvVar,
                           "ANTIGRAVITY_AGENT"};
    }
    if (term_program_lower.find("antigravity") != std::string::npos) {
        return DetectedIde{IdeKind::VsCode, "Antigravity", DetectionSource::EnvVar,
                           std::format("TERM_PROGRAM={}", *term_program)};
    }

    if (get_env_var("CURSOR_TRACE_ID", env_override)) {
        return DetectedIde{IdeKind::VsCode, "Cursor", DetectionSource::EnvVar, "CURSOR_TRACE_ID"};
    }
    if (term_program_lower == "cursor") {
        return DetectedIde{IdeKind::VsCode, "Cursor", DetectionSource::EnvVar,
                           std::format("TERM_PROGRAM={}", *term_program)};
    }

    if (get_env_var("WINDSURF_IPC_HOOK_CLI", env_override)) {
        return DetectedIde{IdeKind::VsCode, "Windsurf", DetectionSource::EnvVar,
                           "WINDSURF_IPC_HOOK_CLI"};
    }
    if (term_program_lower == "windsurf") {
        return DetectedIde{IdeKind::VsCode, "Windsurf", DetectionSource::EnvVar,
                           std::format("TERM_PROGRAM={}", *term_program)};
    }

    if (term_program_lower == "vscode") {
        return DetectedIde{IdeKind::VsCode, "VS Code", DetectionSource::EnvVar,
                           std::format("TERM_PROGRAM={}", *term_program)};
    }
    for (const std::string_view vs_var :
         std::array<std::string_view, 3>{"VSCODE_IPC_HOOK_CLI", "VSCODE_GIT_IPC_HANDLE",
                                         "VSCODE_INJECTION"}) {
        if (get_env_var(vs_var, env_override)) {
            return DetectedIde{IdeKind::VsCode, "VS Code", DetectionSource::EnvVar,
                               std::string(vs_var)};
        }
    }

    if (const auto term_emu = get_env_var("TERMINAL_EMULATOR", env_override)) {
        if (ascii_to_lower(*term_emu).find("jetbrains") != std::string::npos) {
            return DetectedIde{IdeKind::Clion, "CLion", DetectionSource::EnvVar,
                               std::format("TERMINAL_EMULATOR={}", *term_emu)};
        }
    }
    if (get_env_var("IDEA_INITIAL_DIRECTORY", env_override)) {
        return DetectedIde{IdeKind::Clion, "CLion", DetectionSource::EnvVar,
                           "IDEA_INITIAL_DIRECTORY"};
    }
    if (get_env_var("CLION_VM_OPTIONS", env_override)) {
        return DetectedIde{IdeKind::Clion, "CLion", DetectionSource::EnvVar, "CLION_VM_OPTIONS"};
    }

    if (get_env_var("NVIM", env_override)) {
        return DetectedIde{IdeKind::Neovim, "Neovim", DetectionSource::EnvVar, "NVIM"};
    }
    if (get_env_var("NVIM_LISTEN_ADDRESS", env_override)) {
        return DetectedIde{IdeKind::Neovim, "Neovim", DetectionSource::EnvVar,
                           "NVIM_LISTEN_ADDRESS"};
    }

    if (get_env_var("HELIX_RUNTIME", env_override)) {
        return DetectedIde{IdeKind::Helix, "Helix", DetectionSource::EnvVar, "HELIX_RUNTIME"};
    }

    // (c) Workspace/project directory markers (project_dir and up to 2 ancestor dirs).
    if (!project_dir.empty()) {
        std::filesystem::path cur = project_dir.lexically_normal();
        if (cur.filename().empty() && cur != cur.root_path()) {
            cur = cur.parent_path();
        }
        for (int depth = 0; depth <= 2 && !cur.empty(); ++depth) {
            const auto zed_dir = cur / ".zed";
            if (is_existing_dir(zed_dir)) {
                return DetectedIde{IdeKind::Zed, "Zed", DetectionSource::ProjectMarker,
                                   zed_dir.string()};
            }
            const auto vscode_dir = cur / ".vscode";
            if (is_existing_dir(vscode_dir)) {
                return DetectedIde{IdeKind::VsCode, "VS Code", DetectionSource::ProjectMarker,
                                   vscode_dir.string()};
            }
            const auto idea_dir = cur / ".idea";
            if (is_existing_dir(idea_dir)) {
                return DetectedIde{IdeKind::Clion, "CLion", DetectionSource::ProjectMarker,
                                   idea_dir.string()};
            }

            const auto parent = cur.parent_path();
            if (parent.empty() || parent == cur) {
                break;
            }
            cur = parent;
        }
    }

    // (d) Unambiguous host config fallback (only when env_override is nullptr or explicitly
    // supplies HOME / XDG_CONFIG_HOME / APPDATA / LOCALAPPDATA).
    const auto xdg = get_env_var("XDG_CONFIG_HOME", env_override);
    const auto home = get_env_var("HOME", env_override);
#ifdef _WIN32
    const auto appdata = get_env_var("APPDATA", env_override);
    const auto localappdata = get_env_var("LOCALAPPDATA", env_override);
    const bool has_host_env = xdg || home || appdata || localappdata;
#else
    const bool has_host_env = xdg || home;
#endif
    if (has_host_env) {
        std::optional<std::filesystem::path> zed_hit;
#ifdef _WIN32
        if (appdata) {
            const auto p = std::filesystem::path(*appdata) / "Zed";
            if (is_existing_dir(p)) {
                zed_hit = p;
            }
        }
        if (!zed_hit && localappdata) {
            const auto p = std::filesystem::path(*localappdata) / "Zed";
            if (is_existing_dir(p)) {
                zed_hit = p;
            }
        }
        if (!zed_hit && localappdata) {
            const auto p = std::filesystem::path(*localappdata) / "Programs" / "Zed";
            if (is_existing_dir(p)) {
                zed_hit = p;
            }
        }
#endif
        if (!zed_hit && xdg) {
            const auto p = std::filesystem::path(*xdg) / "zed";
            if (is_existing_dir(p)) {
                zed_hit = p;
            }
        }
        if (!zed_hit && home) {
            const auto p = std::filesystem::path(*home) / ".config" / "zed";
            if (is_existing_dir(p)) {
                zed_hit = p;
            }
        }

        struct VsCodeHostCandidate {
            std::string_view dir_name;
            std::string_view display_name;
        };
        constexpr std::array<VsCodeHostCandidate, 4> kVsCodeHostDirs = {{
            {"Code", "VS Code"},
            {"Cursor", "Cursor"},
            {"Antigravity", "Antigravity"},
            {"Windsurf", "Windsurf"},
        }};

        std::optional<std::pair<std::filesystem::path, std::string_view>> vscode_hit;
#ifdef _WIN32
        if (appdata) {
            const auto base = std::filesystem::path(*appdata);
            for (const auto& cand : kVsCodeHostDirs) {
                const auto p = base / cand.dir_name;
                if (is_vscode_host_config_dir(p, cand.dir_name)) {
                    vscode_hit = {p, cand.display_name};
                    break;
                }
            }
        }
#endif
        if (!vscode_hit && home) {
            const auto base = std::filesystem::path(*home) / ".config";
            for (const auto& cand : kVsCodeHostDirs) {
                const auto p = base / cand.dir_name;
                if (is_vscode_host_config_dir(p, cand.dir_name)) {
                    vscode_hit = {p, cand.display_name};
                    break;
                }
            }
        }
        if (!vscode_hit && xdg) {
            const auto base = std::filesystem::path(*xdg);
            for (const auto& cand : kVsCodeHostDirs) {
                const auto p = base / cand.dir_name;
                if (is_vscode_host_config_dir(p, cand.dir_name)) {
                    vscode_hit = {p, cand.display_name};
                    break;
                }
            }
        }

        if (zed_hit && !vscode_hit) {
            return DetectedIde{IdeKind::Zed, "Zed", DetectionSource::HostFallback,
                               zed_hit->string()};
        }
        if (vscode_hit && !zed_hit) {
            return DetectedIde{IdeKind::VsCode, std::string(vscode_hit->second),
                               DetectionSource::HostFallback, vscode_hit->first.string()};
        }
    }

    return DetectedIde{};
}

ClangdInfo discover_clangd(argo::process::ProcessRunner& runner) {
    ClangdInfo info;

    // 1. Probe clang++ to learn the primary compiler major version.
#ifdef _WIN32
    constexpr std::array<std::string_view, 6> kClangBins = {
        "clang++.exe", "clang++-22", "clang++-21", "clang++-20", "clang++-19", "clang++",
    };
#else
    constexpr std::array<std::string_view, 5> kClangBins = {
        "clang++-22", "clang++-21", "clang++-20", "clang++-19", "clang++",
    };
#endif
    for (const std::string_view cand : kClangBins) {
        argo::process::CommandSpec spec;
        spec.args = {std::string(cand), "--version"};
        spec.capture_output = true;
        const auto res = runner.run(spec);
        if (res && res->exit_code == 0) {
            const std::string first_line = trim_first_line(res->output);
            info.clang_major_version = parse_llvm_major_version(first_line);
            break;
        }
    }

    // 2. Build deduplicated clangd candidate list, preferring the clang++ major version.
    std::vector<std::string> candidates;
#ifdef _WIN32
    if (info.clang_major_version) {
        push_unique(candidates, std::format("clangd-{}", *info.clang_major_version));
    }

    // Probe PATH entries (splitting on ';') for existing `clangd.exe`.
    if (const auto path_env = get_env_var("PATH", nullptr)) {
        const std::string_view sv(*path_env);
        std::size_t pos = 0;
        while (pos <= sv.size()) {
            const auto sep = sv.find(';', pos);
            std::string_view dir_sv =
                (sep == std::string_view::npos) ? sv.substr(pos) : sv.substr(pos, sep - pos);
            if (dir_sv.size() >= 2 && dir_sv.front() == '"' && dir_sv.back() == '"') {
                dir_sv = dir_sv.substr(1, dir_sv.size() - 2);
            }
            if (!dir_sv.empty()) {
                const auto cand_path = std::filesystem::path(dir_sv) / "clangd.exe";
                if (const auto ex = argo::fs::exists(cand_path); ex && *ex) {
                    push_unique(candidates, cand_path.string());
                }
            }
            if (sep == std::string_view::npos) {
                break;
            }
            pos = sep + 1;
        }
    }

    push_unique(candidates, "clangd.exe");
    push_unique(candidates, "clangd");
    push_unique(candidates, R"(C:\Program Files\LLVM\bin\clangd.exe)");
    if (const auto pf = get_env_var("ProgramFiles", nullptr)) {
        push_unique(candidates,
                    (std::filesystem::path(*pf) / "LLVM" / "bin" / "clangd.exe").string());
    }

    // Probe standard Visual Studio LLVM locations on disk before invoking `vswhere.exe`
    // so standard VS installs resolve without spawning a slow `vswhere.exe` subprocess.
    constexpr std::array<std::string_view, 8> kVsLlvmFallbacks = {
        R"(C:\Program Files\Microsoft Visual Studio\18\Community\VC\Tools\Llvm\x64\bin\clangd.exe)",
        R"(C:\Program Files\Microsoft Visual Studio\18\Professional\VC\Tools\Llvm\x64\bin\clangd.exe)",
        R"(C:\Program Files\Microsoft Visual Studio\18\Enterprise\VC\Tools\Llvm\x64\bin\clangd.exe)",
        R"(C:\Program Files\Microsoft Visual Studio\18\BuildTools\VC\Tools\Llvm\x64\bin\clangd.exe)",
        R"(C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Tools\Llvm\x64\bin\clangd.exe)",
        R"(C:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Tools\Llvm\x64\bin\clangd.exe)",
        R"(C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Tools\Llvm\x64\bin\clangd.exe)",
        R"(C:\Program Files\Microsoft Visual Studio\2022\BuildTools\VC\Tools\Llvm\x64\bin\clangd.exe)",
    };
    for (const std::string_view p : kVsLlvmFallbacks) {
        if (const auto ex = argo::fs::exists(std::filesystem::path(p)); ex && *ex) {
            push_unique(candidates, std::string(p));
        }
    }
#else
    if (info.clang_major_version) {
        const int maj = *info.clang_major_version;
        push_unique(candidates, std::format("clangd-{}", maj));
        push_unique(candidates, std::format("/usr/bin/clangd-{}", maj));
        push_unique(candidates, std::format("/usr/lib/llvm-{}/bin/clangd", maj));
    }
    push_unique(candidates, "/opt/homebrew/opt/llvm/bin/clangd");
    push_unique(candidates, "/usr/local/opt/llvm/bin/clangd");
    push_unique(candidates, "clangd-21");
    push_unique(candidates, "clangd");
#endif

    // 3. Probe candidates until one exits cleanly.
    auto probe_candidates = [&](std::span<const std::string> list) -> bool {
        for (const std::string& cand : list) {
            argo::process::CommandSpec spec;
            spec.args = {cand, "--version"};
            spec.capture_output = true;
            const auto res = runner.run(spec);
            if (!res || res->exit_code != 0) {
                continue;
            }

            info.found = true;
            info.binary = cand;
            info.version_line = trim_first_line(res->output);
            info.major_version = parse_llvm_major_version(info.version_line);

            const std::filesystem::path bin_path(cand);
            if (bin_path.is_absolute()) {
                info.resolved_path = cand;
            } else {
                info.resolved_path = cand;
#ifdef _WIN32
                if (const auto path_env = get_env_var("PATH", nullptr)) {
                    const std::string probe_name =
                        ascii_to_lower(cand).ends_with(".exe") ? cand : (cand + ".exe");
                    const std::string_view sv(*path_env);
                    std::size_t pos = 0;
                    while (pos <= sv.size()) {
                        const auto sep = sv.find(';', pos);
                        std::string_view dir_sv = (sep == std::string_view::npos)
                                                      ? sv.substr(pos)
                                                      : sv.substr(pos, sep - pos);
                        if (dir_sv.size() >= 2 && dir_sv.front() == '"' && dir_sv.back() == '"') {
                            dir_sv = dir_sv.substr(1, dir_sv.size() - 2);
                        }
                        if (!dir_sv.empty()) {
                            const auto p = std::filesystem::path(dir_sv) / probe_name;
                            if (const auto ex = argo::fs::exists(p); ex && *ex) {
                                info.resolved_path = p.string();
                                break;
                            }
                        }
                        if (sep == std::string_view::npos) {
                            break;
                        }
                        pos = sep + 1;
                    }
                }
#else
                std::vector<std::filesystem::path> probe_paths = {
                    std::filesystem::path("/usr/bin") / cand,
                    std::filesystem::path("/usr/local/bin") / cand,
                };
                if (info.major_version) {
                    probe_paths.push_back(std::filesystem::path(
                        std::format("/usr/lib/llvm-{}/bin/clangd", *info.major_version)));
                }
                for (const auto& p : probe_paths) {
                    const auto ex = argo::fs::exists(p);
                    if (ex && *ex) {
                        info.resolved_path = p.string();
                        break;
                    }
                }
#endif
            }

            info.version_matches = (!info.major_version || !info.clang_major_version ||
                                    *info.major_version == *info.clang_major_version);
            return true;
        }
        return false;
    };

    (void)probe_candidates(candidates);

#ifdef _WIN32
    // Fallback: query Visual Studio installations via `vswhere.exe` only if fast candidates failed.
    if (!info.found) {
        std::vector<std::string> vswhere_bins;
        if (const auto pf86 = get_env_var("ProgramFiles(x86)", nullptr)) {
            push_unique(vswhere_bins, (std::filesystem::path(*pf86) / "Microsoft Visual Studio" /
                                       "Installer" / "vswhere.exe")
                                          .string());
        }
        push_unique(vswhere_bins,
                    R"(C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe)");
        std::vector<std::string> vs_candidates;
        for (const auto& vswhere : vswhere_bins) {
            argo::process::CommandSpec vs_spec;
            vs_spec.args = {vswhere, "-latest", "-products", "*", "-property", "installationPath"};
            vs_spec.capture_output = true;
            const auto vs_res = runner.run(vs_spec);
            if (vs_res && vs_res->exit_code == 0) {
                const std::string install_dir = trim_first_line(vs_res->output);
                if (!install_dir.empty()) {
                    const std::filesystem::path base(install_dir);
                    push_unique(
                        vs_candidates,
                        (base / "VC" / "Tools" / "Llvm" / "x64" / "bin" / "clangd.exe").string());
                    push_unique(
                        vs_candidates,
                        (base / "VC" / "Tools" / "Llvm" / "ARM64" / "bin" / "clangd.exe").string());
                    push_unique(vs_candidates,
                                (base / "VC" / "Tools" / "Llvm" / "bin" / "clangd.exe").string());
                    break;
                }
            }
        }
        (void)probe_candidates(vs_candidates);
    }
#endif

    return info;
}

std::expected<IdeSetupReport, std::string>
setup_ide_lsp(const std::filesystem::path& project_dir, const IdeSetupOptions& opts,
              argo::process::ProcessRunner& runner,
              const std::map<std::string, std::string, std::less<>>* env_override) {
    const auto is_dir = argo::fs::is_directory(project_dir);
    if (!is_dir) {
        return std::unexpected(is_dir.error());
    }
    if (!*is_dir) {
        return std::unexpected(
            std::format("project directory '{}' does not exist", project_dir.string()));
    }

    IdeSetupReport report;
    if (opts.ide == IdeKind::Auto) {
        report.detected = detect_ide(project_dir, env_override);
    } else {
        report.detected = DetectedIde{
            opts.ide,
            std::string(ide_display_name(opts.ide)),
            DetectionSource::Explicit,
            std::format("--ide {}", ide_kind_name(opts.ide)),
        };
    }

    report.clangd = discover_clangd(runner);
    if (!report.clangd.found) {
#ifdef _WIN32
        report.notes.push_back(
            "clangd not found; install LLVM (clangd) or Visual Studio Clang tools for C++23 "
            "module LSP support");
#else
        report.notes.push_back(
            "clangd not found; install clangd-21 (matching clang++) for C++23 module LSP support");
#endif
    } else if (!report.clangd.version_matches && report.clangd.major_version &&
               report.clangd.clang_major_version) {
        report.notes.push_back(std::format(
            "clangd major version {} differs from clang++ {}; C++23 .pcm BMIs require matching "
            "major versions",
            *report.clangd.major_version, *report.clangd.clang_major_version));
    }

    // Always ensure universal `.clangd` at project root.
    constexpr std::string_view kClangdConfig =
        "# Argo C++23 module configuration (--header-insertion=never)\n"
        "CompileFlags:\n"
        "  CompilationDatabase: .\n"
        "Completion:\n"
        "  HeaderInsertion: Never\n";
    if (auto res =
            write_or_preserve_file(project_dir / ".clangd", kClangdConfig, opts.force, report);
        !res) {
        return std::unexpected(res.error());
    }

#ifdef _WIN32
    const std::string clangd_path =
        report.clangd.found ? report.clangd.resolved_path : std::string("clangd");
#else
    const std::string clangd_path =
        report.clangd.found ? report.clangd.resolved_path : std::string("clangd-21");
#endif

    switch (report.detected.kind) {
    case IdeKind::Zed: {
        const std::string zed_settings = std::format(
            "{{\n"
            "  \"lsp\": {{\n"
            "    \"clangd\": {{\n"
            "      \"binary\": {{\n"
            "        \"path\": {},\n"
            "        \"arguments\": [\n"
            "          \"--background-index\",\n"
            "          \"--header-insertion=never\"\n"
            "        ]\n"
            "      }}\n"
            "    }}\n"
            "  }},\n"
            "  \"languages\": {{\n"
            "    \"C++\": {{\n"
            "      \"format_on_save\": \"on\",\n"
            "      \"formatter\": \"language_server\"\n"
            "    }}\n"
            "  }},\n"
            "  \"file_types\": {{\n"
            "    \"TOML\": [\"Argo.lock\", \"**/Argo.lock\"]\n"
            "  }}\n"
            "}}\n",
            json_escape_string(clangd_path));

        if (auto res = write_or_preserve_file(project_dir / ".zed" / "settings.json", zed_settings,
                                              opts.force, report);
            !res) {
            return std::unexpected(res.error());
        }
        break;
    }
    case IdeKind::VsCode: {
        const std::string vscode_settings = std::format(
            "{{\n"
            "  \"clangd.path\": {},\n"
            "  \"clangd.arguments\": [\n"
            "    \"--background-index\",\n"
            "    \"--header-insertion=never\",\n"
            "    \"--clang-tidy\"\n"
            "  ],\n"
            "  \"C_Cpp.intelliSenseEngine\": \"disabled\",\n"
            "  \"files.associations\": {{\n"
            "    \"Argo.lock\": \"toml\"\n"
            "  }}\n"
            "}}\n",
            json_escape_string(clangd_path));

        constexpr std::string_view kVscodeExtensions =
            "{\n"
            "  \"recommendations\": [\n"
            "    \"llvm-vs-code-extensions.vscode-clangd\"\n"
            "  ]\n"
            "}\n";

        if (auto res = write_or_preserve_file(project_dir / ".vscode" / "settings.json",
                                              vscode_settings, opts.force, report);
            !res) {
            return std::unexpected(res.error());
        }
        if (auto res = write_or_preserve_file(project_dir / ".vscode" / "extensions.json",
                                              kVscodeExtensions, opts.force, report);
            !res) {
            return std::unexpected(res.error());
        }
        break;
    }
    case IdeKind::Clion:
        report.notes.push_back("CLion natively opens compile_commands.json (Compilation Database) "
                               "+ .clangd at the project root.");
        break;
    case IdeKind::Neovim:
        report.notes.push_back(
            "Neovim uses .clangd and compile_commands.json at the project root directly.");
        break;
    case IdeKind::Helix:
        report.notes.push_back(
            "Helix uses .clangd and compile_commands.json at the project root directly.");
        break;
    case IdeKind::None:
    case IdeKind::Auto:
        break;
    }

    return report;
}

} // namespace argo::build::ide
