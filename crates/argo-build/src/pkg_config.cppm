export module argo.build.pkg_config;

import std;
import argo.process;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.build.pkg_config`)
// Resolves system C/C++ library compiler & linker flags via `pkg-config`.
// ---------------------------------------------------------------------------

export namespace argo::build {

struct PkgConfigFlags {
    std::vector<std::string> include_dirs = {};
    std::vector<std::string> defines = {};
    std::vector<std::string> flags = {};
    std::vector<std::string> link_dirs = {};
    std::vector<std::string> links = {};
};

// Parses whitespace-separated (and shell-quoted/escaped) `pkg-config` stdout
// into structured compiler and linker flags.
[[nodiscard]] std::expected<PkgConfigFlags, std::string>
parse_pkg_config_tokens(std::string_view stdout_text);

// Invokes `pkg-config --cflags --libs <packages...>` through `runner`.
// Optional `extra_search_paths` are prepended to `PKG_CONFIG_PATH` (useful for
// vcpkg/Conan generated `.pc` files or local prefix installations).
// Returns an empty `PkgConfigFlags` immediately without spawning if `packages`
// is empty.
[[nodiscard]] std::expected<PkgConfigFlags, std::string>
resolve_pkg_config(std::span<const std::string> packages, argo::process::ProcessRunner& runner,
                   std::span<const std::string> extra_search_paths = {});

} // namespace argo::build

// ---------------------------------------------------------------------------
// Implementations
// ---------------------------------------------------------------------------

namespace argo::build {

namespace {

[[nodiscard]] bool is_ws(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

[[nodiscard]] std::expected<std::vector<std::string>, std::string>
tokenize_pkg_config(std::string_view text) {
    std::vector<std::string> tokens;
    std::size_t pos = 0;

    while (pos < text.size()) {
        while (pos < text.size() && is_ws(text[pos])) {
            ++pos;
        }
        if (pos >= text.size()) {
            break;
        }

        std::string current;
        bool has_token = false;
        while (pos < text.size() && !is_ws(text[pos])) {
            const char c = text[pos];
            if (c == '\'') {
                has_token = true;
                ++pos;
                while (pos < text.size() && text[pos] != '\'') {
                    current.push_back(text[pos++]);
                }
                if (pos >= text.size()) {
                    return std::unexpected("unterminated single quote in pkg-config output");
                }
                ++pos; // consume closing '\''
            } else if (c == '"') {
                has_token = true;
                ++pos;
                while (pos < text.size() && text[pos] != '"') {
                    if (text[pos] == '\\' && pos + 1 < text.size()) {
                        const char next = text[pos + 1];
                        if (next == '"' || next == '\\' || next == '$' || next == '`') {
                            current.push_back(next);
                            pos += 2;
                            continue;
                        }
                    }
                    current.push_back(text[pos++]);
                }
                if (pos >= text.size()) {
                    return std::unexpected("unterminated double quote in pkg-config output");
                }
                ++pos; // consume closing '"'
            } else if (c == '\\' && pos + 1 < text.size() &&
                       (is_ws(text[pos + 1]) || text[pos + 1] == '"' || text[pos + 1] == '\'')) {
                has_token = true;
                current.push_back(text[pos + 1]);
                pos += 2;
            } else {
                has_token = true;
                current.push_back(c);
                ++pos;
            }
        }
        if (has_token) {
            tokens.push_back(std::move(current));
        }
    }
    return tokens;
}

void push_unique(std::vector<std::string>& vec, std::string value) {
    if (std::ranges::find(vec, value) == vec.end()) {
        vec.push_back(std::move(value));
    }
}

[[nodiscard]] std::string_view trim_view(std::string_view s) noexcept {
    while (!s.empty() && is_ws(s.front())) {
        s.remove_prefix(1);
    }
    while (!s.empty() && is_ws(s.back())) {
        s.remove_suffix(1);
    }
    return s;
}

} // namespace

std::expected<PkgConfigFlags, std::string> parse_pkg_config_tokens(std::string_view stdout_text) {
    auto tokens = tokenize_pkg_config(stdout_text);
    if (!tokens) {
        return std::unexpected(std::move(tokens.error()));
    }

    PkgConfigFlags out;
    for (std::size_t i = 0; i < tokens->size(); ++i) {
        const std::string& tok = (*tokens)[i];
        if (tok.empty()) {
            continue;
        }

        if (tok == "-I" || tok == "-D" || tok == "-L" || tok == "-l") {
            if (i + 1 >= tokens->size()) {
                return std::unexpected(
                    std::format("pkg-config emitted '{}' without a following argument", tok));
            }
            const std::string& arg = (*tokens)[++i];
            if (tok == "-I") {
                push_unique(out.include_dirs, arg);
            } else if (tok == "-D") {
                push_unique(out.defines, arg);
            } else if (tok == "-L") {
                push_unique(out.link_dirs, arg);
            } else {
                out.links.push_back(arg);
            }
            continue;
        }

        if (tok.starts_with("-I") && tok.size() > 2) {
            push_unique(out.include_dirs, tok.substr(2));
        } else if (tok.starts_with("-D") && tok.size() > 2) {
            push_unique(out.defines, tok.substr(2));
        } else if (tok.starts_with("-L") && tok.size() > 2) {
            push_unique(out.link_dirs, tok.substr(2));
        } else if (tok.starts_with("-l") && tok.size() > 2) {
            out.links.push_back(tok.substr(2));
        } else {
            out.flags.push_back(tok);
        }
    }

    return out;
}

std::expected<PkgConfigFlags, std::string>
resolve_pkg_config(std::span<const std::string> packages, argo::process::ProcessRunner& runner,
                   std::span<const std::string> extra_search_paths) {
    if (packages.empty()) {
        return PkgConfigFlags{};
    }
    for (const auto& pkg : packages) {
        if (pkg.empty()) {
            return std::unexpected("pkg-config package name cannot be empty");
        }
        if (pkg.starts_with('-')) {
            return std::unexpected(
                std::format("invalid pkg-config package name '{}': cannot start with '-'", pkg));
        }
        for (const char ch : pkg) {
            const auto byte = static_cast<unsigned char>(ch);
            if (byte < 0x20u || byte == 0x7fu) {
                return std::unexpected(
                    "invalid pkg-config package name: contains ASCII control characters");
            }
        }
    }

    argo::process::CommandSpec spec;
    spec.args.reserve(3 + packages.size());
    spec.args.emplace_back("pkg-config");
    spec.args.emplace_back("--cflags");
    spec.args.emplace_back("--libs");
    for (const auto& pkg : packages) {
        spec.args.push_back(pkg);
    }
    if (!extra_search_paths.empty()) {
#ifdef _WIN32
        constexpr char kPathListSep = ';';
#else
        constexpr char kPathListSep = ':';
#endif
        std::vector<std::string> dirs;
        for (const auto& dir : extra_search_paths) {
            if (!dir.empty()) {
                push_unique(dirs, dir);
            }
        }
        if (const char* existing = std::getenv("PKG_CONFIG_PATH");
            existing != nullptr && existing[0] != '\0') {
            std::string_view sv(existing);
            std::size_t pos = 0;
            while (pos <= sv.size()) {
                const auto next = sv.find(kPathListSep, pos);
                const auto part =
                    (next == std::string_view::npos) ? sv.substr(pos) : sv.substr(pos, next - pos);
                if (!part.empty()) {
                    push_unique(dirs, std::string(part));
                }
                if (next == std::string_view::npos) {
                    break;
                }
                pos = next + 1;
            }
        }
        if (!dirs.empty()) {
            std::string joined;
            for (std::size_t i = 0; i < dirs.size(); ++i) {
                if (i > 0) {
                    joined.push_back(kPathListSep);
                }
                joined += dirs[i];
            }
            spec.env_overrides.insert_or_assign("PKG_CONFIG_PATH", std::move(joined));
        }
    }
    spec.capture_stderr_separately = true;

    const auto res = runner.run(spec);
    if (!res) {
        return std::unexpected(std::format("failed to run pkg-config (install pkg-config to use "
                                           "[build].pkg_config): {}",
                                           res.error()));
    }
    if (res->exit_code != 0) {
        const std::string_view err_msg =
            !res->stderr_output.empty() ? trim_view(res->stderr_output) : trim_view(res->output);
        if (err_msg.empty()) {
            return std::unexpected(
                std::format("pkg-config failed with exit code {}", res->exit_code));
        }
        return std::unexpected(
            std::format("pkg-config failed (exit {}): {}", res->exit_code, err_msg));
    }

    const std::string_view stdout_view =
        (res->stdout_output.empty() && res->stderr_output.empty() && !res->output.empty())
            ? std::string_view(res->output)
            : std::string_view(res->stdout_output);
    return parse_pkg_config_tokens(stdout_view);
}

} // namespace argo::build
