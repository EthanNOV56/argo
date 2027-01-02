export module argo.compdb;

import std;
import argo.fs;

// ---------------------------------------------------------------------------
// Public API (`argo.compdb`)
// Clang JSON Compilation Database (`compile_commands.json`) generator so
// `clangd` works with C++23 modules directly without CMake — including
// stripping `clangd`-incompatible MSVC `.ifc` BMI flags on MSVC entries.
// ---------------------------------------------------------------------------

export namespace argo::compdb {

struct CompileCommand {
    std::filesystem::path directory;
    std::filesystem::path file;
    std::vector<std::string> arguments;
};

// Strips `clangd`-incompatible MSVC proprietary BMI/depfile flags
// (`/interface`, `/internalPartition`, `/ifcOnly`, `/ifcOutput`, `/reference`,
// `/ifcSearchDir`, `/sourceDependencies`) while preserving compiler driver,
// standard, includes, defines, and user flags.
[[nodiscard]] std::vector<std::string>
sanitize_msvc_args_for_clangd(std::span<const std::string> args);

// Returns a copy of `entry` with MSVC BMI flags stripped when `toolchain_id == "msvc"`
// (or when `toolchain_id` is empty and `entry.arguments[0]` is MSVC `cl`/`cl.exe`).
[[nodiscard]] CompileCommand
sanitize_compile_command_for_clangd(const CompileCommand& entry,
                                    std::string_view toolchain_id = "");

// Escapes a UTF-8 string as a JSON string literal (including surrounding quotes).
[[nodiscard]] std::string json_quote(std::string_view text);

// Serializes compilation entries into pretty-printed `compile_commands.json`
// (automatically sanitizing MSVC `cl.exe` entries for `clangd` compatibility).
[[nodiscard]] std::string format_compile_commands(std::span<const CompileCommand> entries);

// Writes `compile_commands.json` to `output_path`.
[[nodiscard]] std::expected<void, std::string>
write_compile_commands(const std::filesystem::path& output_path,
                       std::span<const CompileCommand> entries);

// Writes `compile_commands.json` to `output_path` only if the file does not exist
// or its contents differ from the newly formatted JSON.
// Returns `true` if written, `false` if already up to date.
[[nodiscard]] std::expected<bool, std::string>
write_compile_commands_if_changed(const std::filesystem::path& output_path,
                                  std::span<const CompileCommand> entries);

} // namespace argo::compdb

// ---------------------------------------------------------------------------
// Implementations
// ---------------------------------------------------------------------------

namespace argo::compdb {

namespace {

[[nodiscard]] std::string to_ascii_lower(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (const char c : sv) {
        out.push_back((c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c);
    }
    return out;
}

[[nodiscard]] bool is_msvc_cl_argv0(std::string_view argv0) {
    const auto sep = argv0.find_last_of("/\\");
    const auto base = (sep == std::string_view::npos) ? argv0 : argv0.substr(sep + 1);
    const std::string low = to_ascii_lower(base);
    return low == "cl" || low == "cl.exe";
}

[[nodiscard]] std::string normalize_msvc_switch_lower(std::string_view arg) {
    if (arg.size() < 2 || (arg[0] != '/' && arg[0] != '-')) {
        return {};
    }
    std::string norm;
    norm.reserve(arg.size());
    norm.push_back('/');
    for (std::size_t i = 1; i < arg.size(); ++i) {
        const char c = arg[i];
        norm.push_back((c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c);
    }
    return norm;
}

} // namespace

std::vector<std::string> sanitize_msvc_args_for_clangd(std::span<const std::string> args) {
    std::vector<std::string> out;
    out.reserve(args.size());

    std::size_t i = 0;
    while (i < args.size()) {
        const std::string norm = normalize_msvc_switch_lower(args[i]);
        if (!norm.empty()) {
            // Standalone MSVC BMI switches (1 token).
            if (norm == "/interface" || norm == "/internalpartition" || norm == "/ifconly") {
                ++i;
                continue;
            }
            // Two-token MSVC BMI / depfile switches (flag + following value argument).
            if (norm == "/ifcoutput" || norm == "/reference" || norm == "/ifcsearchdir" ||
                norm == "/sourcedependencies") {
                i += (i + 1 < args.size()) ? 2 : 1;
                continue;
            }
            // Attached-value MSVC BMI / depfile switches (1 token).
            if (norm.starts_with("/ifcoutput:") || norm.starts_with("/reference:") ||
                norm.starts_with("/ifcsearchdir:") || norm.starts_with("/sourcedependencies:")) {
                ++i;
                continue;
            }
        }
        out.push_back(args[i]);
        ++i;
    }
    return out;
}

CompileCommand sanitize_compile_command_for_clangd(const CompileCommand& entry,
                                                   std::string_view toolchain_id) {
    const bool is_msvc = (toolchain_id == "msvc") ||
                         (toolchain_id.empty() && !entry.arguments.empty() &&
                          is_msvc_cl_argv0(entry.arguments[0]));
    if (!is_msvc) {
        return entry;
    }
    CompileCommand sanitized = entry;
    sanitized.arguments = sanitize_msvc_args_for_clangd(entry.arguments);
    return sanitized;
}

std::string json_quote(std::string_view text) {
    std::string out;
    out.reserve(text.size() + 2);
    out.push_back('"');
    for (const char ch : text) {
        const auto uc = static_cast<unsigned char>(ch);
        switch (uc) {
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        case '\b':
            out += "\\b";
            break;
        case '\f':
            out += "\\f";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\r':
            out += "\\r";
            break;
        case '\t':
            out += "\\t";
            break;
        default:
            if (uc < 0x20U) {
                out += std::format("\\u{:04x}", static_cast<unsigned int>(uc));
            } else {
                out.push_back(static_cast<char>(uc));
            }
            break;
        }
    }
    out.push_back('"');
    return out;
}

std::string format_compile_commands(std::span<const CompileCommand> entries) {
    std::string out = "[\n";
    for (std::size_t i = 0; i < entries.size(); ++i) {
        const auto& e = entries[i];
        const bool needs_msvc_sanitize =
            !e.arguments.empty() && is_msvc_cl_argv0(e.arguments[0]);
        const std::vector<std::string> sanitized =
            needs_msvc_sanitize ? sanitize_msvc_args_for_clangd(e.arguments)
                                : std::vector<std::string>{};
        const std::span<const std::string> args_span =
            needs_msvc_sanitize ? std::span<const std::string>(sanitized)
                                : std::span<const std::string>(e.arguments);

        out += "  {\n";
        out += "    \"directory\": " + json_quote(e.directory.string()) + ",\n";
        out += "    \"file\": " + json_quote(e.file.string()) + ",\n";
        out += "    \"arguments\": [";
        for (std::size_t j = 0; j < args_span.size(); ++j) {
            if (j > 0) {
                out += ", ";
            }
            out += json_quote(args_span[j]);
        }
        out += "]\n";
        out += (i + 1 < entries.size()) ? "  },\n" : "  }\n";
    }
    out += "]\n";
    return out;
}

std::expected<void, std::string> write_compile_commands(const std::filesystem::path& output_path,
                                                        std::span<const CompileCommand> entries) {
    if (const auto parent = output_path.parent_path(); !parent.empty()) {
        if (auto mk = argo::fs::create_directories(parent); !mk) {
            return std::unexpected(mk.error());
        }
    }
    return argo::fs::write_text_file(output_path, format_compile_commands(entries));
}

std::expected<bool, std::string>
write_compile_commands_if_changed(const std::filesystem::path& output_path,
                                  std::span<const CompileCommand> entries) {
    const std::string formatted = format_compile_commands(entries);
    const auto ex = argo::fs::exists(output_path);
    if (ex && *ex) {
        const auto existing = argo::fs::read_text_file(output_path);
        if (existing && *existing == formatted) {
            return false;
        }
    }
    if (const auto parent = output_path.parent_path(); !parent.empty()) {
        if (auto mk = argo::fs::create_directories(parent); !mk) {
            return std::unexpected(mk.error());
        }
    }
    if (auto res = argo::fs::write_text_file(output_path, formatted); !res) {
        return std::unexpected(res.error());
    }
    return true;
}

} // namespace argo::compdb
