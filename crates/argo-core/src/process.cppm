export module argo.process;

import std;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.process`)
// Subprocess execution abstraction.
// Core uses pure ISO C++ `std::system` behind `ProcessRunner` so tests can
// inject a `FakeProcessRunner`, and a future OS shim (posix_spawn/pipe) can
// replace `StdSystemRunner` without touching upper layers.
// ---------------------------------------------------------------------------

export namespace argo::process {

// Escapes a single argument safely for POSIX `/bin/sh`.
// Safe bare tokens (non-empty, containing only [A-Za-z0-9_./:=+-]) are
// returned unquoted for readability; everything else is single-quoted with
// embedded `'` escaped as `'\''`.
[[nodiscard]] std::string shell_quote(std::string_view arg);

// Quotes every argument with `shell_quote` and joins them with single spaces.
[[nodiscard]] std::string join_shell_command(std::span<const std::string> args);

// Quotes a single argument according to Windows `CommandLineToArgvW` / CRT argv rules.
// Bare tokens without whitespace or quotes stay unquoted; embedded quotes and
// trailing/preceding backslashes are escaped deterministically.
[[nodiscard]] std::string win32_quote_arg(std::string_view arg);

// Quotes every argument with `win32_quote_arg` and joins them with single spaces.
[[nodiscard]] std::string join_win32_command(std::span<const std::string> args);

// Parses a Linux-style CPU affinity list (e.g. "0", "0,2", "0-3", "0,2-5,7")
// into a sorted, deduplicated vector of non-negative CPU indices.
// Rejects empty or malformed specifications (e.g. "", "abc", "3-1", "-1").
[[nodiscard]] std::expected<std::vector<int>, std::string>
parse_cpu_list(std::string_view spec);

struct CommandSpec {
    std::vector<std::string> args;
    std::optional<std::filesystem::path> working_dir;
    // When true, pipe-capable runners buffer combined stdout+stderr into
    // `ProcessResult::output` instead of printing directly to the terminal.
    bool capture_output = false;
    // Environment variable overrides injected into the child process in
    // isolation (never mutating the parent process's global `environ`).
    std::map<std::string, std::string> env_overrides = {};
    // When true, pipe-capable runners capture stdout and stderr on separate
    // pipes into `ProcessResult::stdout_output` and `ProcessResult::stderr_output`
    // (and populate `ProcessResult::output` as `stdout_output + stderr_output`
    // for backward compatibility).
    bool capture_stderr_separately = false;
    // Optional Linux-style CPU affinity list (e.g. "0", "0,2", "0-3").
    // When set, `NativeProcessRunner` pins the spawned child process to the
    // requested CPU(s) via `sched_setaffinity` (Linux) or `SetProcessAffinityMask` (Windows).
    std::optional<std::string> cpu_affinity = std::nullopt;
};

struct ProcessResult {
    int exit_code = 0;
    std::string output = {};
    std::string stdout_output = {};
    std::string stderr_output = {};
};

// Abstract interface (analogous to a Rust `trait ProcessRunner`).
// Always declare a virtual destructor on polymorphic base classes!
class ProcessRunner {
  public:
    virtual ~ProcessRunner() = default;

    // Executes `spec` and returns its exit code, or an error string if the
    // command could not be launched at all.
    [[nodiscard]] virtual std::expected<ProcessResult, std::string>
    run(const CommandSpec& spec) = 0;
};

// Pure ISO C++23 implementation backed by `std::system`.
class StdSystemRunner final : public ProcessRunner {
  public:
    [[nodiscard]] std::expected<ProcessResult, std::string> run(const CommandSpec& spec) override;
};

} // namespace argo::process

// ---------------------------------------------------------------------------
// Implementations
// ---------------------------------------------------------------------------

namespace argo::process {

// Helper: returns true if `arg` is non-empty and needs no shell quoting.
[[nodiscard]] bool is_shell_safe_unquoted(std::string_view arg) noexcept {
    if (arg.empty()) {
        return false;
    }
    return std::ranges::all_of(arg, [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
               c == '_' || c == '.' || c == '/' || c == ':' || c == '=' || c == '+' || c == '-';
    });
}

std::string shell_quote(std::string_view arg) {
    if (is_shell_safe_unquoted(arg)) {
        return std::string(arg);
    }
    std::string out = "'";
    out.reserve(arg.size() + 2);
    for (const char c : arg) {
        if (c == '\'') {
            out += R"('\'')";
        } else {
            out.push_back(c);
        }
    }
    out.push_back('\'');
    return out;
}

std::string join_shell_command(std::span<const std::string> args) {
    return args | std::views::transform(shell_quote) | std::views::join_with(' ') |
           std::ranges::to<std::string>();
}

std::string win32_quote_arg(std::string_view arg) {
    if (arg.empty()) {
        return R"("")";
    }
    const bool needs_quotes = arg.find_first_of(" \t\n\v\"") != std::string_view::npos;
    if (!needs_quotes) {
        return std::string(arg);
    }

    std::string out;
    out.reserve(arg.size() + 2);
    out.push_back('"');
    for (std::size_t i = 0; i < arg.size();) {
        std::size_t num_backslashes = 0;
        while (i < arg.size() && arg[i] == '\\') {
            ++num_backslashes;
            ++i;
        }
        if (i == arg.size()) {
            // Double trailing backslashes so they do not escape the closing quote.
            out.append(num_backslashes * 2, '\\');
            break;
        }
        if (arg[i] == '"') {
            // Double backslashes and escape the embedded quote itself.
            out.append(num_backslashes * 2 + 1, '\\');
            out.push_back('"');
            ++i;
        } else {
            out.append(num_backslashes, '\\');
            out.push_back(arg[i]);
            ++i;
        }
    }
    out.push_back('"');
    return out;
}

std::string join_win32_command(std::span<const std::string> args) {
    return args | std::views::transform(win32_quote_arg) | std::views::join_with(' ') |
           std::ranges::to<std::string>();
}

std::expected<std::vector<int>, std::string> parse_cpu_list(std::string_view spec) {
    if (spec.empty()) {
        return std::unexpected("CPU affinity list cannot be empty");
    }

    auto parse_nonneg_int = [](std::string_view tok) -> std::expected<int, std::string> {
        if (tok.empty()) {
            return std::unexpected("empty CPU index");
        }
        for (const char c : tok) {
            if (c < '0' || c > '9') {
                return std::unexpected(
                    std::format("invalid CPU index '{}' (expected non-negative integer)", tok));
            }
        }
        int val = 0;
        const char* const begin = tok.data();
        const char* const end = tok.data() + tok.size();
        const auto [ptr, ec] = std::from_chars(begin, end, val);
        if (ec != std::errc{} || ptr != end || val < 0) {
            return std::unexpected(std::format("CPU index '{}' is out of range", tok));
        }
        return val;
    };

    std::vector<int> cpus;
    std::size_t pos = 0;
    while (true) {
        const std::size_t comma = spec.find(',', pos);
        const std::string_view item =
            (comma == std::string_view::npos) ? spec.substr(pos) : spec.substr(pos, comma - pos);
        if (item.empty()) {
            return std::unexpected(
                std::format("invalid CPU affinity list '{}': empty entry", spec));
        }

        const std::size_t dash = item.find('-');
        if (dash == std::string_view::npos) {
            auto cpu = parse_nonneg_int(item);
            if (!cpu) {
                return std::unexpected(
                    std::format("invalid CPU affinity list '{}': {}", spec, cpu.error()));
            }
            cpus.push_back(*cpu);
        } else {
            if (item.find('-', dash + 1) != std::string_view::npos) {
                return std::unexpected(
                    std::format("invalid CPU range '{}' in '{}'", item, spec));
            }
            const std::string_view lhs = item.substr(0, dash);
            const std::string_view rhs = item.substr(dash + 1);
            auto lo = parse_nonneg_int(lhs);
            if (!lo) {
                return std::unexpected(
                    std::format("invalid CPU range '{}' in '{}': {}", item, spec, lo.error()));
            }
            auto hi = parse_nonneg_int(rhs);
            if (!hi) {
                return std::unexpected(
                    std::format("invalid CPU range '{}' in '{}': {}", item, spec, hi.error()));
            }
            if (*lo > *hi) {
                return std::unexpected(
                    std::format("invalid CPU range '{}' in '{}': start > end", item, spec));
            }
            constexpr int kMaxCpuRangeSpan = 65536;
            if ((*hi - *lo) > kMaxCpuRangeSpan) {
                return std::unexpected(
                    std::format("CPU range '{}' in '{}' exceeds maximum span", item, spec));
            }
            for (int c = *lo; c <= *hi; ++c) {
                cpus.push_back(c);
            }
        }

        if (comma == std::string_view::npos) {
            break;
        }
        pos = comma + 1;
    }

    std::ranges::sort(cpus);
    const auto dup = std::ranges::unique(cpus);
    cpus.erase(dup.begin(), dup.end());
    return cpus;
}

std::expected<ProcessResult, std::string> StdSystemRunner::run(const CommandSpec& spec) {
    if (spec.args.empty()) {
        return std::unexpected("cannot execute empty command");
    }

#ifdef _WIN32
    std::string cmd_line;
    if (spec.working_dir) {
        cmd_line += std::format("cd /d {} && ", win32_quote_arg(spec.working_dir->string()));
    }
    for (const auto& [key, val] : spec.env_overrides) {
        cmd_line += std::format("set \"{}={}\" && ", key, val);
    }
    cmd_line += join_win32_command(spec.args);

    // `std::system` passes the command line to `cmd.exe /c ...`, which strips the
    // outermost quotes when the string both starts and ends with `"`. Wrap the
    // command in an extra pair of quotes if it starts with `"` so quoted executable
    // paths and arguments are preserved intact.
    if (!cmd_line.empty() && cmd_line.front() == '"') {
        cmd_line = std::format("\"{}\"", cmd_line);
    }

    const int raw_status = std::system(cmd_line.c_str());
    if (raw_status == -1) {
        return std::unexpected(std::format("failed to launch command: {}", cmd_line));
    }
    // On Windows, CRT `std::system()` returns the child exit code directly.
    return ProcessResult{raw_status, {}};
#else
    std::string cmd_line;
    if (spec.working_dir) {
        cmd_line = std::format("cd {} && ", shell_quote(spec.working_dir->string()));
    }
    if (!spec.env_overrides.empty()) {
        cmd_line += "env ";
        for (const auto& [key, val] : spec.env_overrides) {
            cmd_line += shell_quote(key + "=" + val);
            cmd_line.push_back(' ');
        }
    }
    cmd_line += join_shell_command(spec.args);

    const int raw_status = std::system(cmd_line.c_str());
    if (raw_status == -1) {
        return std::unexpected(std::format("failed to launch command: {}", cmd_line));
    }

    // Decode POSIX wait status using portable bit operations (no <sys/wait.h>):
    // - Low 7 bits == 0 -> normal exit, exit code is in bits 8..15.
    // - Low 7 bits != 0 -> terminated by signal N -> convention 128 + N.
    const int signal = raw_status & 0x7f;
    const int exit_code = (signal == 0) ? ((raw_status >> 8) & 0xff) : (128 + signal);
    return ProcessResult{exit_code, {}};
#endif
}

} // namespace argo::process
