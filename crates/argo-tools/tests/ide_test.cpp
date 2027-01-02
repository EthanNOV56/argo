import std;
import argo.test;
import argo.fs;
import argo.json;
import argo.process;
import argo.build.ide;

namespace {

class MockIdeRunner final : public argo::process::ProcessRunner {
  public:
    std::map<std::string, std::string, std::less<>> tools;

    [[nodiscard]] std::expected<argo::process::ProcessResult, std::string>
    run(const argo::process::CommandSpec& spec) override {
        if (spec.args.empty()) {
            return std::unexpected("empty command");
        }
        const auto it = tools.find(spec.args[0]);
        if (it != tools.end()) {
            return argo::process::ProcessResult{0, it->second};
        }
        return std::unexpected(std::format("not found: {}", spec.args[0]));
    }
};

using EnvMap = std::map<std::string, std::string, std::less<>>;

} // namespace

int main() {
    argo::test::Context ctx;
    namespace ide = argo::build::ide;

    // 1. parse_ide_kind (valid aliases, case-insensitivity, invalid inputs) & ide_kind_name
    {
        struct Case {
            std::string_view input;
            ide::IdeKind expected;
        };
        constexpr std::array<Case, 16> kValidCases = {{
            {"auto", ide::IdeKind::Auto},
            {"AUTO", ide::IdeKind::Auto},
            {"zed", ide::IdeKind::Zed},
            {"Zed", ide::IdeKind::Zed},
            {"vscode", ide::IdeKind::VsCode},
            {"VSCode", ide::IdeKind::VsCode},
            {"code", ide::IdeKind::VsCode},
            {"cursor", ide::IdeKind::VsCode},
            {"windsurf", ide::IdeKind::VsCode},
            {"antigravity", ide::IdeKind::VsCode},
            {"clion", ide::IdeKind::Clion},
            {"JetBrains", ide::IdeKind::Clion},
            {"nvim", ide::IdeKind::Neovim},
            {"Neovim", ide::IdeKind::Neovim},
            {"helix", ide::IdeKind::Helix},
            {"HX", ide::IdeKind::Helix},
        }};

        for (const auto& tc : kValidCases) {
            const auto parsed = ide::parse_ide_kind(tc.input);
            ctx.expect(parsed.has_value() && *parsed == tc.expected,
                       std::format("parse_ide_kind('{}')", tc.input));
        }

        const auto none_parsed = ide::parse_ide_kind("NONE");
        ctx.expect(none_parsed.has_value() && *none_parsed == ide::IdeKind::None,
                   "parse_ide_kind('NONE')");

        for (const std::string_view bad : {"", "emacs", "sublime", "vim", "unknown-ide"}) {
            const auto parsed = ide::parse_ide_kind(bad);
            ctx.expect(!parsed.has_value() && !parsed.error().empty(),
                       std::format("parse_ide_kind rejects '{}'", bad));
        }

        ctx.expect_eq(ide::ide_kind_name(ide::IdeKind::Auto), std::string_view("auto"),
                      "ide_kind_name Auto");
        ctx.expect_eq(ide::ide_kind_name(ide::IdeKind::Zed), std::string_view("zed"),
                      "ide_kind_name Zed");
        ctx.expect_eq(ide::ide_kind_name(ide::IdeKind::VsCode), std::string_view("vscode"),
                      "ide_kind_name VsCode");
        ctx.expect_eq(ide::ide_kind_name(ide::IdeKind::Clion), std::string_view("clion"),
                      "ide_kind_name Clion");
        ctx.expect_eq(ide::ide_kind_name(ide::IdeKind::Neovim), std::string_view("neovim"),
                      "ide_kind_name Neovim");
        ctx.expect_eq(ide::ide_kind_name(ide::IdeKind::Helix), std::string_view("helix"),
                      "ide_kind_name Helix");
        ctx.expect_eq(ide::ide_kind_name(ide::IdeKind::None), std::string_view("none"),
                      "ide_kind_name None");
    }

    // 2. parse_llvm_major_version
    {
        const auto v1 = ide::parse_llvm_major_version("Ubuntu clang version 21.1.8 (6ubuntu1)");
        ctx.expect(v1.has_value() && *v1 == 21, "Ubuntu clang version 21.1.8 -> 21");

        const auto v2 = ide::parse_llvm_major_version("Ubuntu clangd version 21.1.8 (6ubuntu1)");
        ctx.expect(v2.has_value() && *v2 == 21, "Ubuntu clangd version 21.1.8 -> 21");

        const auto v3 = ide::parse_llvm_major_version("clangd version 19.1.0");
        ctx.expect(v3.has_value() && *v3 == 19, "clangd version 19.1.0 -> 19");

        const auto v4 = ide::parse_llvm_major_version("Apple clang version 16.0.0");
        ctx.expect(v4.has_value() && *v4 == 16, "Apple clang version 16.0.0 -> 16");

        const auto v5 = ide::parse_llvm_major_version("clangd 20.1.4");
        ctx.expect(v5.has_value() && *v5 == 20, "fallback <digits>.<digits> -> 20");

        ctx.expect(!ide::parse_llvm_major_version("").has_value(), "empty version -> nullopt");
        ctx.expect(!ide::parse_llvm_major_version("clangd without digits").has_value(),
                   "non-numeric version -> nullopt");
    }

    // 3. detect_ide via environment variables (deterministic via env_override)
    {
        auto tmp = argo::test::TempDir::create("ide-detect-env");
        ctx.expect(tmp.has_value(), "created temp dir for env detection");
        if (tmp) {
            {
                const EnvMap env = {{"ARGO_IDE", "zed"}, {"TERM_PROGRAM", "vscode"}};
                const auto det = ide::detect_ide(tmp->path(), &env);
                ctx.expect(det.kind == ide::IdeKind::Zed, "ARGO_IDE=zed wins over TERM_PROGRAM");
                ctx.expect(det.source == ide::DetectionSource::EnvVar, "ARGO_IDE source is EnvVar");
                ctx.expect(det.evidence.find("ARGO_IDE") != std::string::npos,
                           "ARGO_IDE evidence recorded");
            }
            {
                const EnvMap env = {{"ARGO_IDE", "none"}, {"ZED_TERM", "1"}};
                const auto det = ide::detect_ide(tmp->path(), &env);
                ctx.expect(det.kind == ide::IdeKind::None, "ARGO_IDE=none suppresses detection");
                ctx.expect(det.source == ide::DetectionSource::EnvVar,
                           "ARGO_IDE=none source is EnvVar");
            }
            {
                const EnvMap env = {{"ZED_TERM", "1"}};
                const auto det = ide::detect_ide(tmp->path(), &env);
                ctx.expect(det.kind == ide::IdeKind::Zed, "ZED_TERM -> Zed");
                ctx.expect_eq(det.display_name, std::string("Zed"), "ZED_TERM display");
                ctx.expect(det.source == ide::DetectionSource::EnvVar, "ZED_TERM source");
            }
            {
                const EnvMap env = {{"ZED_ENVIRONMENT", "worktree-shell"}};
                const auto det = ide::detect_ide(tmp->path(), &env);
                ctx.expect(det.kind == ide::IdeKind::Zed, "ZED_ENVIRONMENT -> Zed");
                ctx.expect_eq(det.display_name, std::string("Zed"), "ZED_ENVIRONMENT display");
                ctx.expect_eq(det.evidence, std::string("ZED_ENVIRONMENT"),
                              "ZED_ENVIRONMENT evidence");
                ctx.expect(det.source == ide::DetectionSource::EnvVar, "ZED_ENVIRONMENT source");
            }
            {
                const EnvMap env = {{"TERM_PROGRAM", "ZeD"}};
                const auto det = ide::detect_ide(tmp->path(), &env);
                ctx.expect(det.kind == ide::IdeKind::Zed,
                           "TERM_PROGRAM=ZeD (case-insensitive) -> Zed");
                ctx.expect_eq(det.display_name, std::string("Zed"), "TERM_PROGRAM=ZeD display");
            }
            {
                const EnvMap env = {{"ZED_ENVIRONMENT", "worktree-shell"},
                                    {"ANTIGRAVITY_AGENT", "1"}};
                const auto det = ide::detect_ide(tmp->path(), &env);
                ctx.expect(det.kind == ide::IdeKind::Zed,
                           "ZED_ENVIRONMENT wins over ANTIGRAVITY_AGENT");
            }
            {
                const EnvMap env = {{"TERM_PROGRAM", "vscode"}};
                const auto det = ide::detect_ide(tmp->path(), &env);
                ctx.expect(det.kind == ide::IdeKind::VsCode, "TERM_PROGRAM=vscode -> VsCode");
                ctx.expect_eq(det.display_name, std::string("VS Code"), "vscode display");
            }
            {
                const EnvMap env = {{"CURSOR_TRACE_ID", "trace-123"}, {"TERM_PROGRAM", "vscode"}};
                const auto det = ide::detect_ide(tmp->path(), &env);
                ctx.expect(det.kind == ide::IdeKind::VsCode, "CURSOR_TRACE_ID -> VsCode");
                ctx.expect_eq(det.display_name, std::string("Cursor"), "Cursor display");
            }
            {
                const EnvMap env = {{"ANTIGRAVITY_AGENT", "1"}, {"VSCODE_INJECTION", "1"}};
                const auto det = ide::detect_ide(tmp->path(), &env);
                ctx.expect(det.kind == ide::IdeKind::VsCode, "ANTIGRAVITY_AGENT -> VsCode");
                ctx.expect_eq(det.display_name, std::string("Antigravity"), "Antigravity display");
            }
            {
                const EnvMap env = {{"TERMINAL_EMULATOR", "JetBrains-JediTerm"}};
                const auto det = ide::detect_ide(tmp->path(), &env);
                ctx.expect(det.kind == ide::IdeKind::Clion, "JetBrains terminal -> Clion");
                ctx.expect_eq(det.display_name, std::string("CLion"), "CLion display");
            }
            {
                const EnvMap env = {{"NVIM", "/run/user/1000/nvim.42"}};
                const auto det = ide::detect_ide(tmp->path(), &env);
                ctx.expect(det.kind == ide::IdeKind::Neovim, "NVIM -> Neovim");
                ctx.expect_eq(det.display_name, std::string("Neovim"), "Neovim display");
            }
            {
                const EnvMap env = {{"HELIX_RUNTIME", "/usr/share/helix/runtime"}};
                const auto det = ide::detect_ide(tmp->path(), &env);
                ctx.expect(det.kind == ide::IdeKind::Helix, "HELIX_RUNTIME -> Helix");
                ctx.expect_eq(det.display_name, std::string("Helix"), "Helix display");
            }
            {
                const EnvMap empty_env;
                const auto det = ide::detect_ide(tmp->path(), &empty_env);
                ctx.expect(det.kind == ide::IdeKind::None &&
                               det.source == ide::DetectionSource::None,
                           "empty env_override does not leak host env");
            }
        }
    }

    // 4. detect_ide via workspace/project directory markers (.zed, .vscode, .idea, ancestor)
    {
        const EnvMap empty_env;

        auto zed_tmp = argo::test::TempDir::create("ide-marker-zed");
        ctx.expect(zed_tmp.has_value(), "created zed marker temp dir");
        if (zed_tmp) {
            ctx.expect(argo::fs::create_directories(zed_tmp->path() / ".zed").has_value(),
                       "created .zed");
            const auto det = ide::detect_ide(zed_tmp->path(), &empty_env);
            ctx.expect(det.kind == ide::IdeKind::Zed &&
                           det.source == ide::DetectionSource::ProjectMarker,
                       ".zed marker detected");

            // Sub-crate 2 levels deep still inherits workspace .zed marker.
            const auto nested = zed_tmp->path() / "crates" / "sub";
            ctx.expect(argo::fs::create_directories(nested).has_value(), "created nested subdir");
            const auto nested_det = ide::detect_ide(nested, &empty_env);
            ctx.expect(nested_det.kind == ide::IdeKind::Zed &&
                           nested_det.source == ide::DetectionSource::ProjectMarker,
                       "ancestor .zed marker detected from 2 levels down");
        }

        auto vs_tmp = argo::test::TempDir::create("ide-marker-vscode");
        ctx.expect(vs_tmp.has_value(), "created vscode marker temp dir");
        if (vs_tmp) {
            ctx.expect(argo::fs::create_directories(vs_tmp->path() / ".vscode").has_value(),
                       "created .vscode");
            const auto det = ide::detect_ide(vs_tmp->path(), &empty_env);
            ctx.expect(det.kind == ide::IdeKind::VsCode &&
                           det.source == ide::DetectionSource::ProjectMarker,
                       ".vscode marker detected");
        }

        auto idea_tmp = argo::test::TempDir::create("ide-marker-idea");
        ctx.expect(idea_tmp.has_value(), "created idea marker temp dir");
        if (idea_tmp) {
            ctx.expect(argo::fs::create_directories(idea_tmp->path() / ".idea").has_value(),
                       "created .idea");
            const auto det = ide::detect_ide(idea_tmp->path(), &empty_env);
            ctx.expect(det.kind == ide::IdeKind::Clion &&
                           det.source == ide::DetectionSource::ProjectMarker,
                       ".idea marker detected");
        }
    }

    // 5. detect_ide via host config fallback (unambiguous vs ambiguous)
    {
        auto proj = argo::test::TempDir::create("ide-host-proj");
        auto fake_home = argo::test::TempDir::create("ide-host-home");
        ctx.expect(proj.has_value() && fake_home.has_value(), "created host fallback temp dirs");
        if (proj && fake_home) {
            ctx.expect(
                argo::fs::create_directories(fake_home->path() / ".config" / "zed").has_value(),
                "created fake .config/zed");
            const EnvMap env = {{"HOME", fake_home->path().string()}};
            const auto only_zed = ide::detect_ide(proj->path(), &env);
            ctx.expect(only_zed.kind == ide::IdeKind::Zed &&
                           only_zed.source == ide::DetectionSource::HostFallback,
                       "only .config/zed -> Zed HostFallback");

            // Adding .config/Code makes host fallback ambiguous -> None.
            ctx.expect(
                argo::fs::create_directories(fake_home->path() / ".config" / "Code").has_value(),
                "created fake .config/Code");
            const auto ambiguous = ide::detect_ide(proj->path(), &env);
            ctx.expect(ambiguous.kind == ide::IdeKind::None &&
                           ambiguous.source == ide::DetectionSource::None,
                       "both .config/zed and .config/Code -> None");

            // Removing .config/zed leaves only .config/Code -> VsCode HostFallback.
            ctx.expect(argo::fs::remove_all(fake_home->path() / ".config" / "zed").has_value(),
                       "removed fake .config/zed");
            const auto only_code = ide::detect_ide(proj->path(), &env);
            ctx.expect(only_code.kind == ide::IdeKind::VsCode &&
                           only_code.source == ide::DetectionSource::HostFallback,
                       "only .config/Code -> VsCode HostFallback");
        }

#ifdef _WIN32
        // Windows host config fallback (%APPDATA%\Code, %APPDATA%\Cursor, %LOCALAPPDATA%\Zed,
        // %APPDATA%\Antigravity)
        auto win_proj = argo::test::TempDir::create("ide-win-host-proj");
        auto win_roaming = argo::test::TempDir::create("ide-win-appdata");
        auto win_local = argo::test::TempDir::create("ide-win-localappdata");
        ctx.expect(win_proj.has_value() && win_roaming.has_value() && win_local.has_value(),
                   "created Windows host fallback temp dirs");
        if (win_proj && win_roaming && win_local) {
            const EnvMap win_env = {
                {"APPDATA", win_roaming->path().string()},
                {"LOCALAPPDATA", win_local->path().string()},
            };

            ctx.expect(argo::fs::create_directories(win_local->path() / "Zed").has_value(),
                       "created LOCALAPPDATA/Zed");
            const auto win_zed = ide::detect_ide(win_proj->path(), &win_env);
            ctx.expect(win_zed.kind == ide::IdeKind::Zed &&
                           win_zed.source == ide::DetectionSource::HostFallback,
                       "%LOCALAPPDATA%\\Zed -> Zed HostFallback");

            ctx.expect(argo::fs::create_directories(win_roaming->path() / "Code").has_value(),
                       "created APPDATA/Code");
            const auto win_amb = ide::detect_ide(win_proj->path(), &win_env);
            ctx.expect(win_amb.kind == ide::IdeKind::None,
                       "both %LOCALAPPDATA%\\Zed and %APPDATA%\\Code -> None");

            ctx.expect(argo::fs::remove_all(win_local->path() / "Zed").has_value(),
                       "removed LOCALAPPDATA/Zed");
            const auto win_code = ide::detect_ide(win_proj->path(), &win_env);
            ctx.expect(win_code.kind == ide::IdeKind::VsCode &&
                           win_code.display_name == "VS Code" &&
                           win_code.source == ide::DetectionSource::HostFallback,
                       "%APPDATA%\\Code -> VS Code HostFallback");

            ctx.expect(argo::fs::remove_all(win_roaming->path() / "Code").has_value(),
                       "removed APPDATA/Code");
            ctx.expect(argo::fs::create_directories(win_roaming->path() / "Cursor").has_value(),
                       "created APPDATA/Cursor");
            const auto win_cursor = ide::detect_ide(win_proj->path(), &win_env);
            ctx.expect(win_cursor.kind == ide::IdeKind::VsCode &&
                           win_cursor.display_name == "Cursor",
                       "%APPDATA%\\Cursor -> Cursor HostFallback");

            ctx.expect(argo::fs::remove_all(win_roaming->path() / "Cursor").has_value(),
                       "removed APPDATA/Cursor");
            ctx.expect(
                argo::fs::create_directories(win_roaming->path() / "Antigravity").has_value(),
                "created APPDATA/Antigravity");
            const auto win_ag = ide::detect_ide(win_proj->path(), &win_env);
            ctx.expect(win_ag.kind == ide::IdeKind::VsCode &&
                           win_ag.display_name == "Antigravity",
                       "%APPDATA%\\Antigravity -> Antigravity HostFallback");

            // Non-IDE Antigravity Desktop/CLI directory (no `User/` profile dir) and
            // `%LOCALAPPDATA%\Antigravity` must not block Zed host detection.
            ctx.expect(argo::fs::write_text_file(
                           win_roaming->path() / "Antigravity" / "app_storage.json", "{}\n")
                           .has_value(),
                       "write non-IDE Antigravity app_storage.json");
            ctx.expect(
                argo::fs::create_directories(win_local->path() / "Antigravity" / "bin").has_value(),
                "created LOCALAPPDATA/Antigravity/bin");
            ctx.expect(argo::fs::create_directories(win_roaming->path() / "Zed").has_value(),
                       "created APPDATA/Zed");
            const auto win_zed_over_agy_app = ide::detect_ide(win_proj->path(), &win_env);
            ctx.expect(win_zed_over_agy_app.kind == ide::IdeKind::Zed &&
                           win_zed_over_agy_app.source == ide::DetectionSource::HostFallback,
                       "%APPDATA%\\Zed detected despite non-IDE %APPDATA%\\Antigravity app dir");

            // Adding VS Code-style `%APPDATA%\Antigravity\User` makes it a real IDE -> ambiguous.
            ctx.expect(
                argo::fs::create_directories(win_roaming->path() / "Antigravity" / "User")
                    .has_value(),
                "created APPDATA/Antigravity/User");
            const auto win_zed_agy_ide_amb = ide::detect_ide(win_proj->path(), &win_env);
            ctx.expect(win_zed_agy_ide_amb.kind == ide::IdeKind::None,
                       "both %APPDATA%\\Zed and %APPDATA%\\Antigravity\\User -> None");

            // `%LOCALAPPDATA%\Programs\Zed` fallback works with HOME unset.
            ctx.expect(argo::fs::remove_all(win_roaming->path() / "Zed").has_value(),
                       "removed APPDATA/Zed");
            ctx.expect(argo::fs::remove_all(win_roaming->path() / "Antigravity").has_value(),
                       "removed APPDATA/Antigravity");
            ctx.expect(
                argo::fs::create_directories(win_local->path() / "Programs" / "Zed").has_value(),
                "created LOCALAPPDATA/Programs/Zed");
            const auto win_prog_zed = ide::detect_ide(win_proj->path(), &win_env);
            ctx.expect(win_prog_zed.kind == ide::IdeKind::Zed &&
                           win_prog_zed.source == ide::DetectionSource::HostFallback,
                       "%LOCALAPPDATA%\\Programs\\Zed -> Zed HostFallback");

            // `%APPDATA%\Windsurf` detected when Zed is absent.
            ctx.expect(argo::fs::remove_all(win_local->path() / "Programs" / "Zed").has_value(),
                       "removed LOCALAPPDATA/Programs/Zed");
            ctx.expect(argo::fs::create_directories(win_roaming->path() / "Windsurf").has_value(),
                       "created APPDATA/Windsurf");
            const auto win_windsurf = ide::detect_ide(win_proj->path(), &win_env);
            ctx.expect(win_windsurf.kind == ide::IdeKind::VsCode &&
                           win_windsurf.display_name == "Windsurf",
                       "%APPDATA%\\Windsurf -> Windsurf HostFallback");
        }
#endif
    }

    // 6. discover_clangd (matching, mismatched, missing)
    {
        {
            MockIdeRunner runner;
            runner.tools = {
                {"clang++-21", "Ubuntu clang version 21.1.8 (6ubuntu1)\n"},
                {"clangd-21", "Ubuntu clangd version 21.1.8 (6ubuntu1)\n"},
            };
            const auto info = ide::discover_clangd(runner);
            ctx.expect(info.found, "matching clangd-21 found");
            ctx.expect_eq(info.binary, std::string("clangd-21"), "binary is clangd-21");
            ctx.expect(!info.resolved_path.empty(), "resolved_path populated");
            ctx.expect(info.major_version.has_value() && *info.major_version == 21,
                       "clangd major == 21");
            ctx.expect(info.clang_major_version.has_value() && *info.clang_major_version == 21,
                       "clang++ major == 21");
            ctx.expect(info.version_matches, "versions match");
        }
        {
            MockIdeRunner runner;
            runner.tools = {
                {"clang++-21", "Ubuntu clang version 21.1.8 (6ubuntu1)\n"},
                {"clangd", "Ubuntu clangd version 18.1.3\n"},
            };
            const auto info = ide::discover_clangd(runner);
            ctx.expect(info.found, "fallback clangd found");
            ctx.expect_eq(info.binary, std::string("clangd"), "binary is clangd");
            ctx.expect(info.major_version.has_value() && *info.major_version == 18,
                       "clangd major == 18");
            ctx.expect(info.clang_major_version.has_value() && *info.clang_major_version == 21,
                       "clang++ major == 21");
            ctx.expect(!info.version_matches, "major mismatch detected");
        }
        {
            MockIdeRunner runner;
            runner.tools = {
                {"clang++-21", "Ubuntu clang version 21.1.8 (6ubuntu1)\n"},
            };
            const auto info = ide::discover_clangd(runner);
            ctx.expect(!info.found, "missing clangd reported");
            ctx.expect(info.clang_major_version.has_value() && *info.clang_major_version == 21,
                       "clang++ major still recorded");
        }
#ifdef _WIN32
        {
            MockIdeRunner runner;
            runner.tools = {
                {"clang++.exe", "clang version 20.1.8\n"},
                {R"(C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe)",
                 R"(C:\VS18\Community)" "\n"},
                {R"(C:\VS18\Community\VC\Tools\Llvm\x64\bin\clangd.exe)",
                 "clangd version 20.1.8\n"},
            };
            const auto info = ide::discover_clangd(runner);
            ctx.expect(info.found, "discover_clangd locates VS clangd.exe via vswhere");
            ctx.expect_eq(info.resolved_path,
                          std::string(R"(C:\VS18\Community\VC\Tools\Llvm\x64\bin\clangd.exe)"),
                          "resolved_path points to VS LLVM clangd.exe");
            ctx.expect(info.version_matches && info.major_version == std::optional<int>{20},
                       "VS clangd major version 20 matches clang++.exe");
        }
#endif
    }

    // 7. setup_ide_lsp for Zed, non-destructive preservation, and force overwrite
    {
        auto tmp = argo::test::TempDir::create("ide-setup-zed");
        ctx.expect(tmp.has_value(), "created zed setup temp dir");
        if (tmp) {
#ifdef _WIN32
            const std::string mock_clangd_abs = R"(C:\Program Files\LLVM\bin\clangd.exe)";
#else
            const std::string mock_clangd_abs = "/usr/bin/clangd-21";
#endif
            MockIdeRunner runner;
            runner.tools = {
                {"clang++-21", "Ubuntu clang version 21.1.8\n"},
                {mock_clangd_abs, "Ubuntu clangd version 21.1.8\n"},
            };
            const EnvMap empty_env;
            const ide::IdeSetupOptions opts{ide::IdeKind::Zed, false};
            const auto res = ide::setup_ide_lsp(tmp->path(), opts, runner, &empty_env);
            ctx.expect(res.has_value(), "setup_ide_lsp(Zed) succeeded");
            if (res) {
                ctx.expect(res->detected.kind == ide::IdeKind::Zed &&
                               res->detected.source == ide::DetectionSource::Explicit,
                           "Zed explicit detection");
                ctx.expect_eq(res->written_files.size(), std::size_t{2},
                              "wrote .clangd and .zed/settings.json");
                ctx.expect_eq(res->preserved_files.size(), std::size_t{0}, "none preserved first");

                const auto clangd_text = argo::fs::read_text_file(tmp->path() / ".clangd");
                ctx.expect(clangd_text.has_value() &&
                               clangd_text->find("HeaderInsertion: Never") != std::string::npos,
                           ".clangd contains HeaderInsertion: Never");

                const auto zed_text =
                    argo::fs::read_text_file(tmp->path() / ".zed" / "settings.json");
                ctx.expect(zed_text.has_value(), "read .zed/settings.json");
                if (zed_text) {
                    const auto parsed = argo::json::parse_json(*zed_text);
                    ctx.expect(parsed.has_value(), ".zed/settings.json parses as valid JSON");
                    if (parsed) {
                        const auto* lsp = parsed->find("lsp");
                        const auto* cld = lsp ? lsp->find("clangd") : nullptr;
                        const auto* bin = cld ? cld->find("binary") : nullptr;
                        const auto* path_val = bin ? bin->find("path") : nullptr;
                        const auto* args_val = bin ? bin->find("arguments") : nullptr;
                        ctx.expect(path_val != nullptr && path_val->as_string() != nullptr &&
                                       *path_val->as_string() == mock_clangd_abs,
                                   "Zed clangd binary.path matches discovered clangd");
                        ctx.expect(args_val != nullptr && args_val->is_array() &&
                                       args_val->as_array()->size() == 2,
                                   "Zed clangd arguments has 2 entries (no --compile-commands-dir)");
                        ctx.expect(zed_text->find("--compile-commands-dir") == std::string::npos,
                                   "Zed settings omits --compile-commands-dir so .clangd governs");

                        const auto* langs = parsed->find("languages");
                        const auto* cpp = langs ? langs->find("C++") : nullptr;
                        const auto* fmt = cpp ? cpp->find("formatter") : nullptr;
                        ctx.expect(fmt != nullptr && fmt->as_string() != nullptr &&
                                       *fmt->as_string() == "language_server",
                                   "Zed C++ formatter is language_server");

                        const auto* file_types = parsed->find("file_types");
                        const auto* toml_types = file_types ? file_types->find("TOML") : nullptr;
                        ctx.expect(toml_types != nullptr && toml_types->is_array() &&
                                       toml_types->as_array()->size() == 2 &&
                                       toml_types->as_array()->at(0).as_string() != nullptr &&
                                       *toml_types->as_array()->at(0).as_string() == "Argo.lock" &&
                                       toml_types->as_array()->at(1).as_string() != nullptr &&
                                       *toml_types->as_array()->at(1).as_string() == "**/Argo.lock",
                                   "Zed file_types.TOML maps Argo.lock and **/Argo.lock");
                    }
                }
            }

            // Customize files and verify non-destructive preservation when force == false.
            const std::string custom_clangd = "# custom user clangd\n";
            const std::string custom_zed = "{\"custom\": true}\n";
            ctx.expect(argo::fs::write_text_file(tmp->path() / ".clangd", custom_clangd).has_value(),
                       "wrote custom .clangd");
            ctx.expect(argo::fs::write_text_file(tmp->path() / ".zed" / "settings.json", custom_zed)
                           .has_value(),
                       "wrote custom .zed/settings.json");

            const auto rerun = ide::setup_ide_lsp(tmp->path(), opts, runner, &empty_env);
            ctx.expect(rerun.has_value(), "non-destructive re-run succeeded");
            if (rerun) {
                ctx.expect_eq(rerun->written_files.size(), std::size_t{0},
                              "re-run wrote 0 files");
                ctx.expect_eq(rerun->preserved_files.size(), std::size_t{2},
                              "re-run preserved both files");
            }
            const auto after_clangd = argo::fs::read_text_file(tmp->path() / ".clangd");
            const auto after_zed =
                argo::fs::read_text_file(tmp->path() / ".zed" / "settings.json");
            ctx.expect(after_clangd.has_value() && *after_clangd == custom_clangd,
                       ".clangd preserved verbatim");
            ctx.expect(after_zed.has_value() && *after_zed == custom_zed,
                       ".zed/settings.json preserved verbatim");

            // Overwrite with force == true.
            const ide::IdeSetupOptions force_opts{ide::IdeKind::Zed, true};
            const auto forced = ide::setup_ide_lsp(tmp->path(), force_opts, runner, &empty_env);
            ctx.expect(forced.has_value(), "forced setup succeeded");
            if (forced) {
                ctx.expect_eq(forced->written_files.size(), std::size_t{2},
                              "force wrote both files");
                ctx.expect_eq(forced->preserved_files.size(), std::size_t{0},
                              "force preserved 0 files");
            }
            const auto regen_zed =
                argo::fs::read_text_file(tmp->path() / ".zed" / "settings.json");
            ctx.expect(regen_zed.has_value() &&
                           regen_zed->find("--header-insertion=never") != std::string::npos,
                       "force regenerated .zed/settings.json");
        }
    }

    // 8. setup_ide_lsp for VS Code (validates settings.json + extensions.json)
    {
        auto tmp = argo::test::TempDir::create("ide-setup-vscode");
        ctx.expect(tmp.has_value(), "created vscode setup temp dir");
        if (tmp) {
#ifdef _WIN32
            const std::string mock_clangd_abs = R"(C:\Program Files\LLVM\bin\clangd.exe)";
#else
            const std::string mock_clangd_abs = "/usr/bin/clangd-21";
#endif
            MockIdeRunner runner;
            runner.tools = {
                {"clang++-21", "Ubuntu clang version 21.1.8\n"},
                {mock_clangd_abs, "Ubuntu clangd version 21.1.8\n"},
            };
            const EnvMap empty_env;
            const auto res = ide::setup_ide_lsp(tmp->path(), ide::IdeSetupOptions{ide::IdeKind::VsCode, false},
                                                runner, &empty_env);
            ctx.expect(res.has_value(), "setup_ide_lsp(VsCode) succeeded");
            if (res) {
                ctx.expect_eq(res->written_files.size(), std::size_t{3},
                              "wrote .clangd, .vscode/settings.json, .vscode/extensions.json");

                const auto settings_text =
                    argo::fs::read_text_file(tmp->path() / ".vscode" / "settings.json");
                ctx.expect(settings_text.has_value(), "read .vscode/settings.json");
                if (settings_text) {
                    const auto parsed = argo::json::parse_json(*settings_text);
                    ctx.expect(parsed.has_value(), ".vscode/settings.json parses as valid JSON");
                    if (parsed) {
                        const auto* path_val = parsed->find("clangd.path");
                        const auto* args_val = parsed->find("clangd.arguments");
                        const auto* cpptools = parsed->find("C_Cpp.intelliSenseEngine");
                        ctx.expect(path_val != nullptr && path_val->as_string() != nullptr &&
                                       *path_val->as_string() == mock_clangd_abs,
                                   "vscode clangd.path matches");
                        ctx.expect(args_val != nullptr && args_val->is_array() &&
                                       args_val->as_array()->size() == 3,
                                   "vscode clangd.arguments has 3 entries (no --compile-commands-dir)");
                        ctx.expect(
                            settings_text->find("--compile-commands-dir") == std::string::npos,
                            "VS Code settings omits --compile-commands-dir so .clangd governs");
                        ctx.expect(cpptools != nullptr && cpptools->as_string() != nullptr &&
                                       *cpptools->as_string() == "disabled",
                                   "C_Cpp.intelliSenseEngine disabled");

                        const auto* assocs = parsed->find("files.associations");
                        const auto* argo_lock = assocs ? assocs->find("Argo.lock") : nullptr;
                        ctx.expect(argo_lock != nullptr && argo_lock->as_string() != nullptr &&
                                       *argo_lock->as_string() == "toml",
                                   "VS Code files.associations maps Argo.lock to toml");
                    }
                }

                const auto ext_text =
                    argo::fs::read_text_file(tmp->path() / ".vscode" / "extensions.json");
                ctx.expect(ext_text.has_value(), "read .vscode/extensions.json");
                if (ext_text) {
                    const auto parsed = argo::json::parse_json(*ext_text);
                    ctx.expect(parsed.has_value(), ".vscode/extensions.json parses as valid JSON");
                    if (parsed) {
                        const auto* recs = parsed->find("recommendations");
                        ctx.expect(recs != nullptr && recs->is_array() &&
                                       recs->as_array()->size() == 1 &&
                                       recs->as_array()->at(0).as_string() != nullptr &&
                                       *recs->as_array()->at(0).as_string() ==
                                           "llvm-vs-code-extensions.vscode-clangd",
                                   "extensions.json recommends vscode-clangd");
                    }
                }
            }
        }
    }

    // 9. setup_ide_lsp for CLion, Neovim, None, plus missing/mismatched clangd notes
    {
        const EnvMap empty_env;

        // CLion + missing clangd note
        if (auto tmp = argo::test::TempDir::create("ide-setup-clion")) {
            MockIdeRunner empty_runner;
            const auto res = ide::setup_ide_lsp(
                tmp->path(), ide::IdeSetupOptions{ide::IdeKind::Clion, false}, empty_runner,
                &empty_env);
            ctx.expect(res.has_value(), "setup_ide_lsp(Clion) succeeded");
            if (res) {
                ctx.expect_eq(res->written_files.size(), std::size_t{1}, "CLion writes .clangd");
                ctx.expect(!res->clangd.found, "clangd missing");
                bool has_missing_note = false;
                bool has_clion_note = false;
                for (const auto& note : res->notes) {
                    if (note.find("clangd not found") != std::string::npos) {
                        has_missing_note = true;
                    }
                    if (note.find("CLion natively opens") != std::string::npos) {
                        has_clion_note = true;
                    }
                }
                ctx.expect(has_missing_note, "emits missing clangd note");
                ctx.expect(has_clion_note, "emits CLion native compdb note");
            }
        }

        // Neovim + mismatched clangd note
        if (auto tmp = argo::test::TempDir::create("ide-setup-neovim")) {
            MockIdeRunner mismatch_runner;
            mismatch_runner.tools = {
                {"clang++-21", "Ubuntu clang version 21.1.8\n"},
                {"clangd", "Ubuntu clangd version 18.1.3\n"},
            };
            const auto res = ide::setup_ide_lsp(
                tmp->path(), ide::IdeSetupOptions{ide::IdeKind::Neovim, false}, mismatch_runner,
                &empty_env);
            ctx.expect(res.has_value(), "setup_ide_lsp(Neovim) succeeded");
            if (res) {
                ctx.expect_eq(res->written_files.size(), std::size_t{1}, "Neovim writes .clangd");
                bool has_mismatch_note = false;
                bool has_nvim_note = false;
                for (const auto& note : res->notes) {
                    if (note.find("differs from clang++") != std::string::npos) {
                        has_mismatch_note = true;
                    }
                    if (note.find("Neovim uses .clangd") != std::string::npos) {
                        has_nvim_note = true;
                    }
                }
                ctx.expect(has_mismatch_note, "emits clangd/clang++ mismatch note");
                ctx.expect(has_nvim_note, "emits Neovim note");
            }
        }

        // None still ensures universal .clangd and creates no IDE directories
        if (auto tmp = argo::test::TempDir::create("ide-setup-none")) {
            MockIdeRunner runner;
            runner.tools = {
                {"clang++-21", "Ubuntu clang version 21.1.8\n"},
                {"clangd-21", "Ubuntu clangd version 21.1.8\n"},
            };
            const auto res = ide::setup_ide_lsp(
                tmp->path(), ide::IdeSetupOptions{ide::IdeKind::None, false}, runner, &empty_env);
            ctx.expect(res.has_value(), "setup_ide_lsp(None) succeeded");
            if (res) {
                ctx.expect_eq(res->written_files.size(), std::size_t{1},
                              "None writes only .clangd");
                const auto zed_exists = argo::fs::exists(tmp->path() / ".zed");
                const auto vs_exists = argo::fs::exists(tmp->path() / ".vscode");
                ctx.expect(zed_exists.has_value() && !*zed_exists, "no .zed dir created");
                ctx.expect(vs_exists.has_value() && !*vs_exists, "no .vscode dir created");
            }
        }

        // Non-existent project_dir fails cleanly
        {
            MockIdeRunner runner;
            const auto res = ide::setup_ide_lsp(
                std::filesystem::path("/nonexistent_argo_ide_project_dir"),
                ide::IdeSetupOptions{ide::IdeKind::None, false}, runner, &empty_env);
            ctx.expect(!res.has_value(), "non-existent project_dir returns error");
        }

#ifdef _WIN32
        // When clangd is missing on Windows, fallback path is "clangd" (not Linux "clangd-21")
        if (auto tmp = argo::test::TempDir::create("ide-win-fallback")) {
            MockIdeRunner empty_runner;
            const auto res = ide::setup_ide_lsp(
                tmp->path(), ide::IdeSetupOptions{ide::IdeKind::VsCode, false}, empty_runner,
                &empty_env);
            ctx.expect(res.has_value(), "Windows fallback setup_ide_lsp(VsCode) succeeds");
            const auto settings_text =
                argo::fs::read_text_file(tmp->path() / ".vscode" / "settings.json");
            ctx.expect(settings_text.has_value() &&
                           settings_text->find("\"clangd.path\": \"clangd\"") !=
                               std::string::npos,
                       "Windows missing clangd falls back to \"clangd\" rather than \"clangd-21\"");
        }
#endif
    }

    return ctx.summary();
}
