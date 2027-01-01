export module argo.compdb;

import std;
import argo.fs;

// ---------------------------------------------------------------------------
// Public API (`argo.compdb`)
// Clang JSON Compilation Database (`compile_commands.json`) generator so
// `clangd` works with C++23 modules directly without CMake!
// ---------------------------------------------------------------------------

export namespace argo::compdb {

struct CompileCommand {
    std::filesystem::path directory;
    std::filesystem::path file;
    std::vector<std::string> arguments;
};

// Escapes a UTF-8 string as a JSON string literal (including surrounding quotes).
[[nodiscard]] std::string json_quote(std::string_view text);

// Serializes compilation entries into pretty-printed `compile_commands.json`.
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
        out += "  {\n";
        out += "    \"directory\": " + json_quote(e.directory.string()) + ",\n";
        out += "    \"file\": " + json_quote(e.file.string()) + ",\n";
        out += "    \"arguments\": [";
        for (std::size_t j = 0; j < e.arguments.size(); ++j) {
            if (j > 0) {
                out += ", ";
            }
            out += json_quote(e.arguments[j]);
        }
        out += "]\n";
        out += (i + 1 < entries.size()) ? "  },\n" : "  }\n";
    }
    out += "]\n";
    return out;
}

std::expected<void, std::string> write_compile_commands(const std::filesystem::path& output_path,
                                                        std::span<const CompileCommand> entries) {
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
    if (auto res = argo::fs::write_text_file(output_path, formatted); !res) {
        return std::unexpected(res.error());
    }
    return true;
}

} // namespace argo::compdb
