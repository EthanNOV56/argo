module;

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <crtdbg.h>
#include <cstdlib>
#include <io.h>
#include <stdio.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

export module argo.ui;

import std;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.ui`)
// Cargo-style stderr status formatting, TTY detection, and verbosity/color
// policy control. Formatting functions are pure so unit tests can verify ANSI
// and plain output deterministically without touching process-global state.
// ---------------------------------------------------------------------------

export namespace argo::ui {

enum class ColorMode {
    Auto,
    Always,
    Never,
};

enum class Verbosity {
    Quiet,
    Normal,
    Verbose,
};

enum class Style {
    Green,
    Cyan,
    Yellow,
    Red,
    Bold,
};

// One-time process console initialization (on Windows: switches console code
// pages to UTF-8 and enables Virtual Terminal ANSI escape processing).
// Safe to call multiple times; a no-op on non-Windows platforms.
void init_console() noexcept;

// Returns true iff stderr (fd 2) is connected to a TTY (and on Windows,
// enables Virtual Terminal processing when stderr is a console handle).
[[nodiscard]] bool is_stderr_tty() noexcept;

// Pure color resolution helper for deterministic unit testing.
// Under `ColorMode::Auto`, returns true iff `is_tty && !no_color_set`.
[[nodiscard]] bool should_use_color(ColorMode mode, bool is_tty, bool no_color_set) noexcept;

// Resolves ANSI color emission for the current process's stderr
// (consulting `is_stderr_tty()` and the `NO_COLOR` environment variable).
[[nodiscard]] bool should_use_color(ColorMode mode) noexcept;

// Parses `"auto"`, `"always"`, or `"never"` into `ColorMode`.
[[nodiscard]] std::expected<ColorMode, std::string> parse_color_mode(std::string_view text);

// Returns the default Cargo-style color for a status verb.
[[nodiscard]] Style style_for_verb(std::string_view verb) noexcept;

// Pure formatter for a Cargo-style right-aligned 12-character status line.
// Example (plain): "   Compiling argo v0.1.0"
// Example (color): "\x1b[1;32m   Compiling\x1b[0m argo v0.1.0"
[[nodiscard]] std::string format_status(std::string_view verb, std::string_view message,
                                        bool use_color, Style style);
[[nodiscard]] std::string format_status(std::string_view verb, std::string_view message,
                                        bool use_color);

// Formats a Cargo-style completion line:
// "    Finished <profile> [<summary>] target(s) in <X.XX>s"
[[nodiscard]] std::string format_finished(std::string_view profile, std::string_view summary,
                                          double elapsed_seconds, bool use_color);

class Reporter {
  public:
    explicit Reporter(Verbosity verbosity = Verbosity::Normal, ColorMode color = ColorMode::Auto,
                      std::ostream* out = nullptr) noexcept;

    [[nodiscard]] Verbosity verbosity() const noexcept;
    [[nodiscard]] bool use_color() const noexcept;

    // Emits a Cargo-style status line unless `Verbosity::Quiet`.
    void status(std::string_view verb, std::string_view message) const;
    void status(std::string_view verb, std::string_view message, Style style) const;

    // Emits a Cargo-style Finished line unless `Verbosity::Quiet`.
    void finished(std::string_view profile, std::string_view summary, double elapsed_seconds) const;

    // Emits a Cargo-style Warning line unless `Verbosity::Quiet`.
    void warning(std::string_view message) const;

    // Always emits a Cargo-style Error line (even in `Verbosity::Quiet`).
    void error(std::string_view message) const;

    // Emits an executed subprocess command line ONLY in `Verbosity::Verbose`.
    void command(std::span<const std::string> args) const;

    // Emits a verbose diagnostic line ONLY in `Verbosity::Verbose`.
    void detail(std::string_view message) const;

  private:
    Verbosity verbosity_ = Verbosity::Normal;
    bool use_color_ = false;
    std::ostream* out_ = &std::cerr;
};

} // namespace argo::ui

// ---------------------------------------------------------------------------
// Implementations
// ---------------------------------------------------------------------------

namespace argo::ui {

namespace {

[[nodiscard]] constexpr std::string_view ansi_prefix(Style style) noexcept {
    switch (style) {
    case Style::Green:
        return "\x1b[1;32m";
    case Style::Cyan:
        return "\x1b[1;36m";
    case Style::Yellow:
        return "\x1b[1;33m";
    case Style::Red:
        return "\x1b[1;31m";
    case Style::Bold:
        return "\x1b[1m";
    }
    return "\x1b[1m";
}

constexpr std::string_view kAnsiReset = "\x1b[0m";

[[nodiscard]] std::string format_command_args(std::span<const std::string> args) {
    std::string joined;
    for (std::size_t i = 0; i < args.size(); ++i) {
        if (i > 0) {
            joined.push_back(' ');
        }
        const std::string_view arg = args[i];
        const bool needs_quotes =
            arg.empty() || arg.find_first_of(" \t\n'\"") != std::string_view::npos;
        if (!needs_quotes) {
            joined.append(arg);
        } else {
            joined.push_back('\'');
            for (const char c : arg) {
                if (c == '\'') {
                    joined += R"('\'')";
                } else {
                    joined.push_back(c);
                }
            }
            joined.push_back('\'');
        }
    }
    return joined;
}

} // namespace

void init_console() noexcept {
#ifdef _WIN32
    static std::once_flag once;
    std::call_once(once, []() noexcept {
        ::SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
        ::_set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#ifdef _DEBUG
        ::_CrtSetReportMode(_CRT_WARN, _CRTDBG_MODE_FILE);
        ::_CrtSetReportFile(_CRT_WARN, _CRTDBG_FILE_STDERR);
        ::_CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE);
        ::_CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDERR);
        ::_CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
        ::_CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
#endif
        (void)::SetConsoleOutputCP(CP_UTF8);
        (void)::SetConsoleCP(CP_UTF8);
        auto enable_vt = [](DWORD std_id) noexcept {
            const HANDLE h = ::GetStdHandle(std_id);
            if (h == nullptr || h == INVALID_HANDLE_VALUE) {
                return;
            }
            DWORD mode = 0;
            if (::GetConsoleMode(h, &mode) != 0 && (mode & ENABLE_VIRTUAL_TERMINAL_PROCESSING) == 0) {
                (void)::SetConsoleMode(h, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
            }
        };
        enable_vt(STD_ERROR_HANDLE);
        enable_vt(STD_OUTPUT_HANDLE);
    });
#endif
}

bool is_stderr_tty() noexcept {
#ifdef _WIN32
    if (::_isatty(::_fileno(stderr)) == 0) {
        return false;
    }
    // `_isatty` also returns non-zero for `NUL`/character devices; verifying
    // `GetConsoleMode` ensures stderr is an actual console and enables VT ANSI escapes.
    const HANDLE h = ::GetStdHandle(STD_ERROR_HANDLE);
    if (h == nullptr || h == INVALID_HANDLE_VALUE) {
        return false;
    }
    DWORD mode = 0;
    if (::GetConsoleMode(h, &mode) == 0) {
        return false;
    }
    if ((mode & ENABLE_VIRTUAL_TERMINAL_PROCESSING) == 0) {
        if (::SetConsoleMode(h, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING) == 0) {
            return false;
        }
    }
    return true;
#else
    return ::isatty(STDERR_FILENO) != 0;
#endif
}

bool should_use_color(ColorMode mode, bool is_tty, bool no_color_set) noexcept {
    switch (mode) {
    case ColorMode::Always:
        return true;
    case ColorMode::Never:
        return false;
    case ColorMode::Auto:
        return is_tty && !no_color_set;
    }
    return false;
}

bool should_use_color(ColorMode mode) noexcept {
    const char* no_color = std::getenv("NO_COLOR");
    const bool no_color_set = (no_color != nullptr && no_color[0] != '\0');
    return should_use_color(mode, is_stderr_tty(), no_color_set);
}

std::expected<ColorMode, std::string> parse_color_mode(std::string_view text) {
    if (text == "auto") {
        return ColorMode::Auto;
    }
    if (text == "always") {
        return ColorMode::Always;
    }
    if (text == "never") {
        return ColorMode::Never;
    }
    return std::unexpected(
        std::format("invalid --color value '{}' (expected 'auto', 'always', or 'never')", text));
}

Style style_for_verb(std::string_view verb) noexcept {
    if (verb == "Error") {
        return Style::Red;
    }
    if (verb == "Warning") {
        return Style::Yellow;
    }
    if (verb == "Updating" || verb == "Fetching" || verb == "Locking" || verb == "Checking" ||
        verb == "Packaging" || verb == "Uploading" || verb == "Uninstalling") {
        return Style::Cyan;
    }
    return Style::Green;
}

std::string format_status(std::string_view verb, std::string_view message, bool use_color,
                          Style style) {
    const std::string aligned = std::format("{:>12}", verb);
    std::string out;
    if (use_color) {
        out.append(ansi_prefix(style));
        out.append(aligned);
        out.append(kAnsiReset);
    } else {
        out.append(aligned);
    }
    if (!message.empty()) {
        out.push_back(' ');
        out.append(message);
    }
    return out;
}

std::string format_status(std::string_view verb, std::string_view message, bool use_color) {
    return format_status(verb, message, use_color, style_for_verb(verb));
}

std::string format_finished(std::string_view profile, std::string_view summary,
                            double elapsed_seconds, bool use_color) {
    const std::string detail =
        summary.empty()
            ? std::format("{} target(s) in {:.2f}s", profile, elapsed_seconds)
            : std::format("{} [{}] target(s) in {:.2f}s", profile, summary, elapsed_seconds);
    return format_status("Finished", detail, use_color, Style::Green);
}

Reporter::Reporter(Verbosity verbosity, ColorMode color, std::ostream* out) noexcept
    : verbosity_(verbosity), use_color_(should_use_color(color)),
      out_(out != nullptr ? out : &std::cerr) {}

Verbosity Reporter::verbosity() const noexcept {
    return verbosity_;
}

bool Reporter::use_color() const noexcept {
    return use_color_;
}

void Reporter::status(std::string_view verb, std::string_view message) const {
    status(verb, message, style_for_verb(verb));
}

void Reporter::status(std::string_view verb, std::string_view message, Style style) const {
    if (verbosity_ == Verbosity::Quiet) {
        return;
    }
    (*out_) << format_status(verb, message, use_color_, style) << '\n';
}

void Reporter::finished(std::string_view profile, std::string_view summary,
                        double elapsed_seconds) const {
    if (verbosity_ == Verbosity::Quiet) {
        return;
    }
    (*out_) << format_finished(profile, summary, elapsed_seconds, use_color_) << '\n';
}

void Reporter::warning(std::string_view message) const {
    if (verbosity_ == Verbosity::Quiet) {
        return;
    }
    (*out_) << format_status("Warning", message, use_color_, Style::Yellow) << '\n';
}

void Reporter::error(std::string_view message) const {
    (*out_) << format_status("Error", message, use_color_, Style::Red) << '\n';
}

void Reporter::command(std::span<const std::string> args) const {
    if (verbosity_ != Verbosity::Verbose || args.empty()) {
        return;
    }
    const std::string rendered = std::format("`{}`", format_command_args(args));
    (*out_) << format_status("Running", rendered, use_color_, Style::Cyan) << '\n';
}

void Reporter::detail(std::string_view message) const {
    if (verbosity_ != Verbosity::Verbose) {
        return;
    }
    (*out_) << format_status("Verbose", message, use_color_, Style::Cyan) << '\n';
}

} // namespace argo::ui
