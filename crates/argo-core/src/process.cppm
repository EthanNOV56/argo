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

std::expected<ProcessResult, std::string> StdSystemRunner::run(const CommandSpec& spec) {
    if (spec.args.empty()) {
        return std::unexpected("cannot execute empty command");
    }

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
}

} // namespace argo::process
