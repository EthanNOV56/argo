export module argo.build.xrepo;

import std;
import argo.process;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.build.xrepo`)
// Lightweight adapter around `xrepo` (xmake-repo) so Argo packages can pull
// 1,500+ compiled C/C++ libraries with automatic Clang+libc++ / GCC+libstdc++
// ABI alignment, optional auto-install, and standard `-I`/`-D`/`-L`/`-l` flag
// extraction.
// ---------------------------------------------------------------------------

export namespace argo::build {

struct XrepoOptions {
    std::string toolchain = "clang";     // "clang" | "gcc" | "msvc" | "clang-cl"
#ifdef _WIN32
    std::string stdlib = "msvc-stl";     // "msvc-stl" | "libc++" | "libstdc++"
#else
    std::string stdlib = "libc++";       // "libc++" | "libstdc++"
#endif
    std::string mode = "debug";          // "debug" | "release"
    std::string configs_override = {};   // Overrides default `--configs=...` when non-empty
    bool auto_install = true;            // Run `xrepo install -y` if `fetch` misses
    bool offline = false;                // Never attempt network install when true
    std::string xrepo_bin = "xrepo";
};

struct XrepoFlags {
    std::vector<std::string> include_dirs = {};
    std::vector<std::string> defines = {};
    std::vector<std::string> flags = {};
    std::vector<std::string> link_dirs = {};
    std::vector<std::string> links = {};
    std::vector<std::string> link_flags = {};
};

// Computes the effective `--configs=...` string for `xrepo` to prevent
// `libstdc++` vs `libc++` ABI mismatches under Clang+libc++.
[[nodiscard]] std::string effective_xrepo_configs(const XrepoOptions& opts);

// Parses shell-tokenized `xrepo fetch --cflags --ldflags` stdout into
// structured compiler & linker flags. Filters out conflicting `-std=c++*` and
// `-stdlib=*` flags so Argo remains consistently on C++23 with its configured
// standard library.
[[nodiscard]] std::expected<XrepoFlags, std::string>
parse_xrepo_flags(std::string_view stdout_text);

// Resolves `packages` via `xrepo fetch --cflags --ldflags` (auto-installing via
// `xrepo install -y` on miss when `opts.auto_install && !opts.offline`).
// Returns empty `XrepoFlags` immediately without spawning if `packages` is empty.
[[nodiscard]] std::expected<XrepoFlags, std::string>
resolve_xrepo_packages(std::span<const std::string> packages, const XrepoOptions& opts,
                       argo::process::ProcessRunner& runner);

} // namespace argo::build

// ---------------------------------------------------------------------------
// Implementations
// ---------------------------------------------------------------------------

namespace argo::build {

namespace {

[[nodiscard]] bool is_ws(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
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

void push_unique(std::vector<std::string>& vec, std::string value) {
    if (std::ranges::find(vec, value) == vec.end()) {
        vec.push_back(std::move(value));
    }
}

[[nodiscard]] constexpr char lower_ascii_char(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

[[nodiscard]] bool equals_icase(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (lower_ascii_char(a[i]) != lower_ascii_char(b[i])) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool starts_with_icase(std::string_view s, std::string_view prefix) noexcept {
    if (s.size() < prefix.size()) {
        return false;
    }
    return equals_icase(s.substr(0, prefix.size()), prefix);
}

[[nodiscard]] bool ends_with_icase(std::string_view s, std::string_view suffix) noexcept {
    if (s.size() < suffix.size()) {
        return false;
    }
    return equals_icase(s.substr(s.size() - suffix.size()), suffix);
}

[[nodiscard]] bool is_valid_msvc_define(std::string_view def) noexcept {
    if (def.empty()) {
        return false;
    }
    const auto eq = def.find('=');
    const std::string_view name = (eq == std::string_view::npos) ? def : def.substr(0, eq);
    if (name.empty()) {
        return false;
    }
    const char first = name.front();
    const bool first_ok =
        (first >= 'a' && first <= 'z') || (first >= 'A' && first <= 'Z') || first == '_';
    if (!first_ok) {
        return false;
    }
    for (const char c : name) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_';
        if (!ok) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool is_direct_lib_path(std::string_view tok) noexcept {
    if (tok.empty() || tok.starts_with('-')) {
        return false;
    }
    if (tok.starts_with('/') && tok.contains(':')) {
        return false;
    }
    return tok.ends_with(".a") || tok.ends_with(".so") || tok.contains(".so.") ||
           tok.ends_with(".dylib") || ends_with_icase(tok, ".lib") || ends_with_icase(tok, ".dll");
}

[[nodiscard]] bool is_shared_lib_path(std::string_view tok) noexcept {
    return tok.ends_with(".so") || tok.contains(".so.") || tok.ends_with(".dylib") ||
           ends_with_icase(tok, ".dll");
}

// Extracts the parent directory portably across both `/` and `\` separators so
// Windows library paths (e.g. `C:\xrepo\bin\extra.dll`) work identically on POSIX.
[[nodiscard]] std::string portable_parent_dir(std::string_view p) {
    const std::size_t sep = p.find_last_of("/\\");
    if (sep == std::string_view::npos) {
        return {};
    }
    if (sep == 0) {
        return std::string(p.substr(0, 1));
    }
    if (sep == 2 && p[1] == ':' &&
        ((p[0] >= 'a' && p[0] <= 'z') || (p[0] >= 'A' && p[0] <= 'Z'))) {
        return std::string(p.substr(0, 3));
    }
    return std::string(p.substr(0, sep));
}

[[nodiscard]] std::expected<std::vector<std::string>, std::string>
tokenize_xrepo_output(std::string_view text) {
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
                    return std::unexpected("unterminated single quote in xrepo output");
                }
                ++pos;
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
                    return std::unexpected("unterminated double quote in xrepo output");
                }
                ++pos;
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

[[nodiscard]] std::vector<std::string> build_xrepo_args(std::string_view subcmd,
                                                        std::span<const std::string> packages,
                                                        const XrepoOptions& opts,
                                                        const std::string& configs) {
    std::vector<std::string> args;
    args.reserve(8 + packages.size());
    args.push_back(opts.xrepo_bin.empty() ? std::string("xrepo") : opts.xrepo_bin);
    args.emplace_back(subcmd);
    if (subcmd == "fetch") {
        args.emplace_back("--cflags");
        args.emplace_back("--ldflags");
    } else if (subcmd == "install") {
        args.emplace_back("-y");
    }
    if (!opts.mode.empty()) {
        args.emplace_back("-m");
        args.push_back(opts.mode);
    }
    if (!opts.toolchain.empty()) {
        args.push_back("--toolchain=" + opts.toolchain);
    }
    if (!configs.empty()) {
        args.push_back("--configs=" + configs);
    }
    for (const auto& pkg : packages) {
        args.push_back(pkg);
    }
    return args;
}

} // namespace

std::string effective_xrepo_configs(const XrepoOptions& opts) {
    if (!opts.configs_override.empty()) {
        return opts.configs_override;
    }
    if (const char* env_cfg = std::getenv("ARGO_XREPO_CONFIGS");
        env_cfg != nullptr && env_cfg[0] != '\0') {
        return std::string(env_cfg);
    }
#ifdef _WIN32
    // On Windows targeting the MSVC ABI (msvc, clang-cl, or Windows clang),
    // do not hardcode Unix libc++ flags.
    return {};
#else
    if (opts.toolchain == "clang" && opts.stdlib == "libc++") {
        return "runtimes='c++_shared',cxxflags='-stdlib=libc++'";
    }
    return {};
#endif
}

std::expected<XrepoFlags, std::string> parse_xrepo_flags(std::string_view stdout_text) {
    auto tokens = tokenize_xrepo_output(stdout_text);
    if (!tokens) {
        return std::unexpected(std::move(tokens.error()));
    }

    XrepoFlags out;
    bool after_link = false;
    for (std::size_t i = 0; i < tokens->size(); ++i) {
        const std::string& tok = (*tokens)[i];
        if (tok.empty()) {
            continue;
        }

        // Preserve Argo's C++23 and configured stdlib; ignore older `-std=c++*`,
        // `/std:c++*`, and `-stdlib=*`.
        if (tok.starts_with("-std=c++") || tok.starts_with("-stdlib=") ||
            starts_with_icase(tok, "/std:c++") || starts_with_icase(tok, "-std:c++")) {
            continue;
        }

        // MSVC `/link` separates compile options from trailing linker arguments.
        if (equals_icase(tok, "/link")) {
            after_link = true;
            continue;
        }

        if (tok == "-I" || tok == "-isystem" || tok == "-D" || tok == "-L" || tok == "-l" ||
            tok == "-framework" || (!after_link && (tok == "/I" || tok == "/external:I" ||
                                                    tok == "/D"))) {
            if (i + 1 >= tokens->size()) {
                return std::unexpected(
                    std::format("xrepo emitted '{}' without a following argument", tok));
            }
            const std::string& arg = (*tokens)[++i];
            if (tok == "-I" || tok == "-isystem" || tok == "/I" || tok == "/external:I") {
                push_unique(out.include_dirs, arg);
            } else if (tok == "-D" || tok == "/D") {
                push_unique(out.defines, arg);
            } else if (tok == "-L") {
                push_unique(out.link_dirs, arg);
            } else if (tok == "-l") {
                out.links.push_back(arg);
            } else {
                out.link_flags.push_back(tok);
                out.link_flags.push_back(arg);
            }
            continue;
        }

        if ((starts_with_icase(tok, "/LIBPATH:") || starts_with_icase(tok, "-LIBPATH:")) &&
            tok.size() > 9) {
            push_unique(out.link_dirs, tok.substr(9));
        } else if (tok.starts_with("-I") && tok.size() > 2) {
            push_unique(out.include_dirs, tok.substr(2));
        } else if (tok.starts_with("-isystem") && tok.size() > 8) {
            push_unique(out.include_dirs, tok.substr(8));
        } else if (!after_link && tok.starts_with("/I") && tok.size() > 2 &&
                   !is_direct_lib_path(tok)) {
            push_unique(out.include_dirs, tok.substr(2));
        } else if (!after_link && tok.starts_with("/external:I") && tok.size() > 11) {
            push_unique(out.include_dirs, tok.substr(11));
        } else if (tok.starts_with("-D") && tok.size() > 2) {
            push_unique(out.defines, tok.substr(2));
        } else if (!after_link && tok.starts_with("/D") && tok.size() > 2 &&
                   !is_direct_lib_path(tok) && is_valid_msvc_define(std::string_view(tok).substr(2))) {
            push_unique(out.defines, tok.substr(2));
        } else if (tok.starts_with("-L") && tok.size() > 2) {
            push_unique(out.link_dirs, tok.substr(2));
        } else if (tok.starts_with("-l") && tok.size() > 2) {
            out.links.push_back(tok.substr(2));
        } else if (tok.starts_with("-Wl,")) {
            push_unique(out.link_flags, tok);
        } else if (tok == "-pthread") {
            push_unique(out.flags, tok);
            push_unique(out.link_flags, tok);
        } else if (is_direct_lib_path(tok)) {
            if (is_shared_lib_path(tok)) {
                const std::string parent = portable_parent_dir(tok);
                if (!parent.empty()) {
                    push_unique(out.link_dirs, parent);
                }
            }
            out.links.push_back(tok);
        } else if (after_link) {
            push_unique(out.link_flags, tok);
        } else {
            push_unique(out.flags, tok);
        }
    }

    return out;
}

std::expected<XrepoFlags, std::string>
resolve_xrepo_packages(std::span<const std::string> packages, const XrepoOptions& opts,
                       argo::process::ProcessRunner& runner) {
    if (packages.empty()) {
        return XrepoFlags{};
    }
    for (const auto& pkg : packages) {
        if (pkg.empty()) {
            return std::unexpected("xrepo package name cannot be empty");
        }
        if (pkg.starts_with('-')) {
            return std::unexpected(
                std::format("invalid xrepo package name '{}': cannot start with '-'", pkg));
        }
        for (const char ch : pkg) {
            const auto byte = static_cast<unsigned char>(ch);
            if (byte < 0x20u || byte == 0x7fu) {
                return std::unexpected(
                    "invalid xrepo package name: contains ASCII control characters");
            }
        }
    }

    const std::string configs = effective_xrepo_configs(opts);

    auto run_fetch = [&]() -> std::expected<argo::process::ProcessResult, std::string> {
        argo::process::CommandSpec spec;
        spec.args = build_xrepo_args("fetch", packages, opts, configs);
        spec.capture_stderr_separately = true;
        auto res = runner.run(spec);
        if (!res) {
            return std::unexpected(std::format(
                "failed to run xrepo (install xmake/xrepo to use [build].xrepo): {}", res.error()));
        }
        return res;
    };

    auto fetch_res = run_fetch();
    if (!fetch_res) {
        return std::unexpected(fetch_res.error());
    }

    if (fetch_res->exit_code != 0 && opts.auto_install && !opts.offline) {
        argo::process::CommandSpec install_spec;
        install_spec.args = build_xrepo_args("install", packages, opts, configs);
        install_spec.capture_stderr_separately = true;
        const auto inst_res = runner.run(install_spec);
        if (!inst_res) {
            return std::unexpected(std::format("failed to run xrepo install: {}", inst_res.error()));
        }
        if (inst_res->exit_code != 0) {
            const std::string_view err = !inst_res->stderr_output.empty()
                                             ? trim_view(inst_res->stderr_output)
                                             : trim_view(inst_res->output);
            return std::unexpected(
                std::format("xrepo install failed (exit {}): {}", inst_res->exit_code, err));
        }

        fetch_res = run_fetch();
        if (!fetch_res) {
            return std::unexpected(fetch_res.error());
        }
    }

    if (fetch_res->exit_code != 0) {
        const std::string_view err = !fetch_res->stderr_output.empty()
                                         ? trim_view(fetch_res->stderr_output)
                                         : trim_view(fetch_res->output);
        if (err.empty()) {
            return std::unexpected(
                std::format("xrepo fetch failed with exit code {}", fetch_res->exit_code));
        }
        return std::unexpected(
            std::format("xrepo fetch failed (exit {}): {}", fetch_res->exit_code, err));
    }

    const std::string_view stdout_view =
        (fetch_res->stdout_output.empty() && fetch_res->stderr_output.empty() &&
         !fetch_res->output.empty())
            ? std::string_view(fetch_res->output)
            : std::string_view(fetch_res->stdout_output);
    return parse_xrepo_flags(stdout_view);
}

} // namespace argo::build
