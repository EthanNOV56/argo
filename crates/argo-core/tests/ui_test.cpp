import std;
import argo.test;
import argo.ui;

int main() {
    argo::test::Context ctx;
    using argo::ui::ColorMode;
    using argo::ui::Reporter;
    using argo::ui::Style;
    using argo::ui::Verbosity;

    // 1. parse_color_mode
    {
        const auto m_auto = argo::ui::parse_color_mode("auto");
        ctx.expect(m_auto.has_value() && *m_auto == ColorMode::Auto, "parses 'auto'");

        const auto m_always = argo::ui::parse_color_mode("always");
        ctx.expect(m_always.has_value() && *m_always == ColorMode::Always, "parses 'always'");

        const auto m_never = argo::ui::parse_color_mode("never");
        ctx.expect(m_never.has_value() && *m_never == ColorMode::Never, "parses 'never'");

        const auto m_bad = argo::ui::parse_color_mode("rainbow");
        ctx.expect(!m_bad.has_value(), "rejects invalid color mode");
    }

    // 2. Pure should_use_color truth table
    ctx.expect(argo::ui::should_use_color(ColorMode::Always, false, true),
               "Always overrides non-TTY and NO_COLOR");
    ctx.expect(!argo::ui::should_use_color(ColorMode::Never, true, false),
               "Never disables color even on TTY");
    ctx.expect(argo::ui::should_use_color(ColorMode::Auto, true, false),
               "Auto enables color on TTY when NO_COLOR unset");
    ctx.expect(!argo::ui::should_use_color(ColorMode::Auto, false, false),
               "Auto disables color on non-TTY");
    ctx.expect(!argo::ui::should_use_color(ColorMode::Auto, true, true),
               "Auto respects NO_COLOR even on TTY");

    // 3. Pure format_status: plain & ANSI formatting
    {
        const std::string plain =
            argo::ui::format_status("Compiling", "argo v0.2.0", /*use_color=*/false);
        ctx.expect_eq(plain, std::string("   Compiling argo v0.2.0"),
                      "plain status is right-aligned to 12 chars");
        ctx.expect(plain.find('\x1b') == std::string::npos,
                   "plain status contains no ANSI escapes");

        const std::string full_width =
            argo::ui::format_status("Uninstalling", "argo", /*use_color=*/false);
        ctx.expect_eq(full_width, std::string("Uninstalling argo"),
                      "12-char verb has no leading spaces");

        const std::string empty_msg = argo::ui::format_status("Checking", "", /*use_color=*/false);
        ctx.expect_eq(empty_msg, std::string("    Checking"), "empty message omits trailing space");

        const std::string green =
            argo::ui::format_status("Compiling", "argo v0.2.0", /*use_color=*/true);
        ctx.expect_eq(green, std::string("\x1b[1;32m   Compiling\x1b[0m argo v0.2.0"),
                      "Compiling uses bold green ANSI sequence");

        const std::string cyan = argo::ui::format_status("Updating", "index", /*use_color=*/true);
        ctx.expect_eq(cyan, std::string("\x1b[1;36m    Updating\x1b[0m index"),
                      "Updating uses bold cyan ANSI sequence");

        const std::string yellow =
            argo::ui::format_status("Warning", "unused dep", /*use_color=*/true);
        ctx.expect_eq(yellow, std::string("\x1b[1;33m     Warning\x1b[0m unused dep"),
                      "Warning uses bold yellow ANSI sequence");

        const std::string red =
            argo::ui::format_status("Error", "build failed", /*use_color=*/true);
        ctx.expect_eq(red, std::string("\x1b[1;31m       Error\x1b[0m build failed"),
                      "Error uses bold red ANSI sequence");

        const std::string explicit_style =
            argo::ui::format_status("Custom", "ok", /*use_color=*/true, Style::Bold);
        ctx.expect_eq(explicit_style, std::string("\x1b[1m      Custom\x1b[0m ok"),
                      "explicit Style::Bold respected");
    }

    // 4. format_finished
    {
        const std::string fin_plain =
            argo::ui::format_finished("dev", "unoptimized + debuginfo", 1.25, /*use_color=*/false);
        ctx.expect_eq(fin_plain,
                      std::string("    Finished dev [unoptimized + debuginfo] target(s) in 1.25s"),
                      "format_finished plain output matches Cargo format");

        const std::string fin_color =
            argo::ui::format_finished("release", "optimized", 0.05, /*use_color=*/true);
        ctx.expect_eq(
            fin_color,
            std::string("\x1b[1;32m    Finished\x1b[0m release [optimized] target(s) in 0.05s"),
            "format_finished color output uses bold green");
    }

    // 5. Reporter verbosity levels (Quiet, Normal, Verbose) and color toggle
    {
        const std::vector<std::string> cmd_args = {"clang++-21", "-std=c++23", "my file.cpp"};

        // Quiet: suppresses status/finished/warning/command/detail, keeps error
        std::ostringstream quiet_out;
        const Reporter quiet(Verbosity::Quiet, ColorMode::Never, &quiet_out);
        quiet.status("Compiling", "demo v0.1.0");
        quiet.finished("dev", "unoptimized", 0.10);
        quiet.warning("minor note");
        quiet.command(cmd_args);
        quiet.detail("cache hit");
        quiet.error("fatal failure");
        ctx.expect_eq(quiet_out.str(), std::string("       Error fatal failure\n"),
                      "Quiet emits only errors");

        // Normal: emits status/finished/warning/error, suppresses command & detail
        std::ostringstream normal_out;
        const Reporter normal(Verbosity::Normal, ColorMode::Never, &normal_out);
        normal.status("Compiling", "demo v0.1.0");
        normal.warning("minor note");
        normal.command(cmd_args);
        normal.detail("cache hit");
        normal.finished("dev", "unoptimized", 0.10);
        normal.error("fatal failure");
        ctx.expect_eq(normal_out.str(),
                      std::string("   Compiling demo v0.1.0\n"
                                  "     Warning minor note\n"
                                  "    Finished dev [unoptimized] target(s) in 0.10s\n"
                                  "       Error fatal failure\n"),
                      "Normal emits status/warning/finished/error and hides verbose output");

        // Verbose + Always color: emits command and detail too, with ANSI codes
        std::ostringstream verbose_out;
        const Reporter verbose(Verbosity::Verbose, ColorMode::Always, &verbose_out);
        ctx.expect(verbose.use_color(), "ColorMode::Always sets use_color()");
        verbose.command(cmd_args);
        verbose.detail("scan cache miss");
        const std::string vtext = verbose_out.str();
        ctx.expect(
            vtext.find("\x1b[1;36m     Running\x1b[0m `clang++-21 -std=c++23 'my file.cpp'`\n") !=
                std::string::npos,
            "Verbose prints quoted command with cyan Running verb");
        ctx.expect(vtext.find("\x1b[1;36m     Verbose\x1b[0m scan cache miss\n") !=
                       std::string::npos,
                   "Verbose prints detail lines");
    }

    // 6. Console init & TTY detection smoke check (idempotent across platforms)
    {
        argo::ui::init_console();
        argo::ui::init_console();
        const bool tty = argo::ui::is_stderr_tty();
        (void)tty;
        ctx.expect(true, "init_console and is_stderr_tty execute cleanly");
    }

    return ctx.summary();
}
