import std;
import argo.test;
import argo.fs;
import argo.process;
import argo.process.native;
import argo.scanner;
import argo.scan_deps;
import argo.toolchain;
import argo.toolchain.vs_env;

namespace {

class MockScanDepsRunner final : public argo::process::ProcessRunner {
  public:
    std::set<std::string, std::less<>> available_tools;
    int scan_exit_code = 0;
    std::string scan_stdout;
    std::string scan_stderr;
    std::vector<argo::process::CommandSpec> recorded;

    [[nodiscard]] std::expected<argo::process::ProcessResult, std::string>
    run(const argo::process::CommandSpec& spec) override {
        recorded.push_back(spec);
        if (spec.args.size() == 2 && spec.args[1] == "--version") {
            if (available_tools.contains(spec.args[0])) {
                return argo::process::ProcessResult{0, "LLVM version 21.0.0\n"};
            }
            return std::unexpected("not found");
        }
        return argo::process::ProcessResult{scan_exit_code, scan_stdout + scan_stderr, scan_stdout,
                                            scan_stderr};
    }
};

} // namespace

int main() {
    argo::test::Context ctx;
    using argo::scanner::ScannerMode;

    // 1. parse_scanner_mode
    {
        const auto m_auto = argo::scanner::parse_scanner_mode("auto");
        ctx.expect(m_auto.has_value() && *m_auto == ScannerMode::Auto, "parses 'auto'");
        const auto m_fast = argo::scanner::parse_scanner_mode("fast");
        ctx.expect(m_fast.has_value() && *m_fast == ScannerMode::Fast, "parses 'fast'");
        const auto m_csd = argo::scanner::parse_scanner_mode("clang-scan-deps");
        ctx.expect(m_csd.has_value() && *m_csd == ScannerMode::ClangScanDeps,
                   "parses 'clang-scan-deps'");
        ctx.expect(!argo::scanner::parse_scanner_mode("invalid").has_value(),
                   "rejects unknown scanner mode");
    }

    // 2. discover_clang_scan_deps(runner) + in-process caching (#22.1)
    {
        argo::scanner::clear_scan_deps_cache();
        MockScanDepsRunner runner;
        runner.available_tools = {"clang-scan-deps-21", "clang-scan-deps"};
        const auto found = argo::scanner::discover_clang_scan_deps(runner);
        ctx.expect(found.has_value() && *found == "clang-scan-deps-21",
                   "prefers clang-scan-deps-21");
        const std::size_t probes_after_first = runner.recorded.size();
        ctx.expect(probes_after_first >= 1, "first discovery ran --version probe");

        // Second call MUST hit the in-process cache with 0 extra subprocesses!
        const auto cached = argo::scanner::discover_clang_scan_deps(runner);
        ctx.expect(cached.has_value() && *cached == "clang-scan-deps-21",
                   "cached discovery returns clang-scan-deps-21");
        ctx.expect_eq(runner.recorded.size(), probes_after_first,
                      "second discover_clang_scan_deps call spawns 0 extra probes");

        argo::scanner::clear_scan_deps_cache();
        MockScanDepsRunner fallback;
        fallback.available_tools = {"clang-scan-deps"};
        const auto fb = argo::scanner::discover_clang_scan_deps(fallback);
        ctx.expect(fb.has_value() && *fb == "clang-scan-deps", "falls back to clang-scan-deps");

        argo::scanner::clear_scan_deps_cache();
        MockScanDepsRunner none;
        ctx.expect(!argo::scanner::discover_clang_scan_deps(none).has_value(),
                   "fails cleanly when clang-scan-deps is missing");
        const std::size_t miss_probes = none.recorded.size();
        ctx.expect(!argo::scanner::discover_clang_scan_deps(none).has_value(),
                   "cached miss still fails cleanly");
        ctx.expect_eq(none.recorded.size(), miss_probes,
                      "negative discovery result is also cached (0 extra probes)");
        argo::scanner::clear_scan_deps_cache();
    }

    // 3. parse_p1689_json: primary interface, interface partition, internal partition, .cpp, errors
    {
        const std::string primary_json = R"({
            "version": 1,
            "revision": 0,
            "rules": [{
                "primary-output": "/dev/null",
                "provides": [{"logical-name": "argo.core", "is-interface": true}],
                "requires": [{"logical-name": "std"}, {"logical-name": "argo.fs"}, {"logical-name": "std"}]
            }]
        })";
        const auto parsed = argo::scanner::parse_p1689_json(primary_json);
        ctx.expect(parsed.has_value(), "parses primary interface P1689R5 JSON");
        if (parsed) {
            ctx.expect(parsed->exported_module.has_value() &&
                           *parsed->exported_module == "argo.core",
                       "exported_module == argo.core");
            ctx.expect(!parsed->impl_module.has_value(), "impl_module unset");
            ctx.expect(!parsed->is_partition, "not a partition");
            ctx.expect_eq(parsed->primary_module, std::string("argo.core"), "primary_module");
            ctx.expect_eq(parsed->imports.size(), std::size_t{2}, "deduplicates imports");
        }

        // Interface partition with shorthand :helper in requires
        const std::string part_json = R"({
            "version": 1,
            "rules": [{
                "provides": [{"logical-name": "my.mod:api", "is-interface": true}],
                "requires": [{"logical-name": ":helper"}, {"logical-name": "std"}]
            }]
        })";
        const auto part = argo::scanner::parse_p1689_json(part_json);
        ctx.expect(part.has_value(), "parses interface partition");
        if (part) {
            ctx.expect(part->exported_module.has_value() && *part->exported_module == "my.mod:api",
                       "partition exported_module");
            ctx.expect(part->is_partition, "is_partition == true");
            ctx.expect_eq(part->primary_module, std::string("my.mod"), "partition primary_module");
            ctx.expect_eq(part->imports.size(), std::size_t{2}, "2 partition imports");
            if (part->imports.size() == 2) {
                ctx.expect_eq(part->imports[0], std::string("my.mod:helper"),
                              "shorthand partition resolved against primary_module");
            }
        }

        // Internal partition (`is-interface: false`)
        const std::string internal_part_json = R"({
            "version": 1,
            "rules": [{
                "provides": [{"logical-name": "my.mod:detail", "is-interface": false}],
                "requires": [{"logical-name": "std"}]
            }]
        })";
        const auto ipart = argo::scanner::parse_p1689_json(internal_part_json);
        ctx.expect(ipart.has_value(), "parses internal partition");
        if (ipart) {
            ctx.expect(!ipart->exported_module.has_value(), "no exported_module for internal part");
            ctx.expect(ipart->impl_module.has_value() && *ipart->impl_module == "my.mod:detail",
                       "impl_module set for internal partition");
            ctx.expect(ipart->is_partition, "internal partition sets is_partition");
            ctx.expect_eq(ipart->primary_module, std::string("my.mod"), "internal primary_module");
        }

        // Non-module .cpp (no provides)
        const std::string cpp_json = R"({
            "version": 1,
            "rules": [{"requires": [{"logical-name": "std"}, {"logical-name": "argo.core"}]}]
        })";
        const auto cpp = argo::scanner::parse_p1689_json(cpp_json);
        ctx.expect(cpp.has_value() && !cpp->exported_module && !cpp->impl_module &&
                       cpp->imports.size() == 2,
                   "parses regular .cpp P1689R5 JSON");

        // Error cases
        ctx.expect(!argo::scanner::parse_p1689_json("not json").has_value(),
                   "rejects invalid JSON");
        ctx.expect(!argo::scanner::parse_p1689_json("{}").has_value(),
                   "rejects missing rules array");
        ctx.expect(!argo::scanner::parse_p1689_json(R"({"rules":[{"provides":[{}]}]})").has_value(),
                   "rejects provides missing logical-name");
    }

    // 4. Dual-engine behavior: Auto (clean vs conditional), Auto fallback warning, Fast,
    // ClangScanDeps
    {
        const std::string clean_src = "export module clean;\nimport std;\n";
        const std::string cond_src =
            "export module cond;\n#ifdef ENABLE_A\nimport mod_a;\n#else\nimport mod_b;\n#endif\n";
        const std::vector<std::string> flags = {"-DENABLE_A"};

        // Auto on clean file -> fast path, zero subprocesses
        MockScanDepsRunner runner;
        const auto clean_res =
            argo::scanner::scan_file_dual_engine("src/clean.cppm", clean_src, ScannerMode::Auto,
                                                 "clang++-21", flags, "clang-scan-deps-21", runner);
        ctx.expect(clean_res.has_value() && !clean_res->used_p1689 && !clean_res->warning,
                   "Auto skips clang-scan-deps on unconditional file");
        ctx.expect(runner.recorded.empty(), "zero subprocesses for clean Auto scan");

        // Fast on conditional file -> fast path, zero subprocesses
        const auto fast_res =
            argo::scanner::scan_file_dual_engine("src/cond.cppm", cond_src, ScannerMode::Fast,
                                                 "clang++-21", flags, "clang-scan-deps-21", runner);
        ctx.expect(fast_res.has_value() && !fast_res->used_p1689,
                   "Fast mode never invokes clang-scan-deps");
        ctx.expect(runner.recorded.empty(), "zero subprocesses in Fast mode");

        // Auto on conditional file -> triggers P1689R5!
        runner.scan_stdout = R"({
            "version": 1,
            "rules": [{
                "provides": [{"logical-name": "cond", "is-interface": true}],
                "requires": [{"logical-name": "mod_a"}]
            }]
        })";
        const auto cond_res =
            argo::scanner::scan_file_dual_engine("src/cond.cppm", cond_src, ScannerMode::Auto,
                                                 "clang++-21", flags, "clang-scan-deps-21", runner);
        ctx.expect(cond_res.has_value() && cond_res->used_p1689 && !cond_res->warning,
                   "Auto delegates conditional file to clang-scan-deps");
        if (cond_res) {
            ctx.expect_eq(cond_res->deps.imports.size(), std::size_t{1},
                          "P1689R5 resolved only active #ifdef branch");
            if (cond_res->deps.imports.size() == 1) {
                ctx.expect_eq(cond_res->deps.imports[0], std::string("mod_a"),
                              "active branch import is mod_a");
            }
        }
        ctx.expect_eq(runner.recorded.size(), std::size_t{1}, "invoked clang-scan-deps once");

        // Auto on conditional file when clang-scan-deps is unavailable -> warns & falls back
        argo::scanner::clear_scan_deps_cache();
        MockScanDepsRunner missing_tool;
        const auto fb_res = argo::scanner::scan_file_dual_engine(
            "src/cond.cppm", cond_src, ScannerMode::Auto, "clang++-21", flags, "", missing_tool);
        ctx.expect(fb_res.has_value() && !fb_res->used_p1689 && fb_res->warning.has_value(),
                   "Auto warns and falls back when clang-scan-deps is missing");

        // Explicit ClangScanDeps mode fails when tool is unavailable
        const auto strict_err = argo::scanner::scan_file_dual_engine(
            "src/clean.cppm", clean_src, ScannerMode::ClangScanDeps, "clang++-21", flags, "",
            missing_tool);
        ctx.expect(!strict_err.has_value(),
                   "ClangScanDeps mode fails cleanly when clang-scan-deps is missing");

        // Repeated dual-engine calls with empty scan_deps_bin probe --version only ONCE
        argo::scanner::clear_scan_deps_cache();
        MockScanDepsRunner cached_dual;
        cached_dual.available_tools = {"clang-scan-deps-21"};
        cached_dual.scan_stdout = runner.scan_stdout;
        const auto d1 = argo::scanner::scan_file_dual_engine(
            "src/c1.cppm", cond_src, ScannerMode::Auto, "clang++-21", flags, "", cached_dual);
        const auto d2 = argo::scanner::scan_file_dual_engine(
            "src/c2.cppm", cond_src, ScannerMode::Auto, "clang++-21", flags, "", cached_dual);
        ctx.expect(d1.has_value() && d1->used_p1689 && d2.has_value() && d2->used_p1689,
                   "repeated dual-engine scans with auto-discovery succeed");
        const auto version_probes = std::ranges::count_if(
            cached_dual.recorded, [](const argo::process::CommandSpec& s) {
                return s.args.size() == 2 && s.args[1] == "--version";
            });
        ctx.expect_eq(version_probes, std::ptrdiff_t{1},
                      "repeated dual-engine scans cache clang-scan-deps discovery (1 --version probe)");
        argo::scanner::clear_scan_deps_cache();
    }

    // 5. Optional live clang-scan-deps integration check (if installed on host)
    if (const auto live_bin = argo::scanner::discover_clang_scan_deps(); live_bin) {
        const auto tmp = argo::test::TempDir::create("scan-deps-live");
        ctx.expect(tmp.has_value(), "created temp dir for live clang-scan-deps test");
        if (tmp) {
            std::string live_compiler = "clang++-21";
            std::string_view live_stdlib;
            std::map<std::string, std::string> live_env;
            if (const auto cfg = argo::toolchain::discover_clang_config()) {
                live_compiler = cfg->compiler;
                live_stdlib = cfg->msvc_abi ? "msvc-stl" : "libc++";
                live_env = cfg->env_overrides;
            }

            const auto file = tmp->path() / "cond.cppm";
            const std::string src = "export module demo.cond:part;\n"
                                    "import std;\n"
                                    "#ifdef USE_EXTRA\n"
                                    "import extra.mod;\n"
                                    "#endif\n";
            ctx.expect(argo::fs::write_text_file(file, src).has_value(), "wrote cond.cppm");

            argo::process::NativeProcessRunner posix;
            const std::vector<std::string> with_def = {"-DUSE_EXTRA"};
            const auto r_on = argo::scanner::scan_file_dual_engine(
                file, src, ScannerMode::Auto, live_compiler, with_def, *live_bin, posix, "c++23",
                live_stdlib, live_env);
            ctx.expect(r_on.has_value() && r_on->used_p1689,
                       "live clang-scan-deps runs on conditional file with -DUSE_EXTRA");
            if (r_on) {
                ctx.expect(r_on->deps.is_partition && r_on->deps.primary_module == "demo.cond",
                           "live P1689R5 detects partition");
                const bool has_extra =
                    std::ranges::find(r_on->deps.imports, "extra.mod") != r_on->deps.imports.end();
                ctx.expect(has_extra, "live P1689R5 includes extra.mod when -DUSE_EXTRA defined");
            }

            const std::vector<std::string> no_def;
            const auto r_off = argo::scanner::scan_file_dual_engine(
                file, src, ScannerMode::Auto, live_compiler, no_def, *live_bin, posix, "c++23",
                live_stdlib, live_env);
            ctx.expect(r_off.has_value() && r_off->used_p1689,
                       "live clang-scan-deps runs without -DUSE_EXTRA");
            if (r_off) {
                const bool has_extra = std::ranges::find(r_off->deps.imports, "extra.mod") !=
                                       r_off->deps.imports.end();
                ctx.expect(!has_extra,
                           "live P1689R5 excludes extra.mod when -DUSE_EXTRA is absent");
            }

            // Live scan with explicit cxx_standard = "c++20" and "c++26"
            const auto mod20_file = tmp->path() / "mod20.cppm";
            const std::string mod20_src = "export module demo.cpp20;\n"
                                          "#ifdef USE_A\n"
                                          "import helper.a;\n"
                                          "#endif\n";
            ctx.expect(argo::fs::write_text_file(mod20_file, mod20_src).has_value(),
                       "wrote mod20.cppm");
            const std::vector<std::string> use_a = {"-DUSE_A"};
            const auto r_20 = argo::scanner::scan_file_dual_engine(
                mod20_file, mod20_src, ScannerMode::Auto, live_compiler, use_a, *live_bin, posix,
                "c++20", live_stdlib, live_env);
            ctx.expect(r_20.has_value() && r_20->used_p1689,
                       "live clang-scan-deps runs cleanly with cxx_standard='c++20'");
            if (r_20) {
                const bool has_a = std::ranges::find(r_20->deps.imports, "helper.a") !=
                                   r_20->deps.imports.end();
                ctx.expect(has_a, "live c++20 P1689R5 finds helper.a");
            }

            const auto r_26 = argo::scanner::scan_file_p1689(
                mod20_file, live_compiler, use_a, *live_bin, posix, "c++26", live_stdlib, live_env);
            ctx.expect(r_26.has_value() && r_26->exported_module.has_value() &&
                           *r_26->exported_module == "demo.cpp20",
                       "live scan_file_p1689 runs cleanly with cxx_standard='c++26'");
        }
    }

    // 6. cxx_standard forwarding in scan_file_p1689 and scan_file_dual_engine (mocked)
    {
        auto has_token = [](const std::vector<std::string>& args, std::string_view needle) {
            return std::ranges::find(args, needle) != args.end();
        };

        MockScanDepsRunner runner;
        runner.scan_stdout = R"({
            "version": 1,
            "rules": [{
                "provides": [{"logical-name": "ed.mod", "is-interface": true}],
                "requires": [{"logical-name": "dep.a"}]
            }]
        })";

        const std::vector<std::string> no_flags;
        const std::string cond_src =
            "export module ed.mod;\n#ifdef X\nimport dep.a;\n#endif\n";

        // Default omits cxx_standard -> -std=c++23
        ctx.expect(argo::scanner::scan_file_p1689("src/ed.cppm", "clang++-21", no_flags,
                                                  "clang-scan-deps-21", runner)
                       .has_value(),
                   "scan_file_p1689 default standard succeeds");
        // Explicit empty string -> falls back to -std=c++23
        ctx.expect(argo::scanner::scan_file_p1689("src/ed.cppm", "clang++-21", no_flags,
                                                  "clang-scan-deps-21", runner, "")
                       .has_value(),
                   "scan_file_p1689 empty standard succeeds");
        // Explicit c++20 via scan_file_p1689
        ctx.expect(argo::scanner::scan_file_p1689("src/ed.cppm", "clang++-21", no_flags,
                                                  "clang-scan-deps-21", runner, "c++20")
                       .has_value(),
                   "scan_file_p1689 c++20 succeeds");
        // Explicit c++26 via scan_file_dual_engine
        const auto dual_26 = argo::scanner::scan_file_dual_engine(
            "src/ed.cppm", cond_src, ScannerMode::Auto, "clang++-21", no_flags,
            "clang-scan-deps-21", runner, "c++26");
        ctx.expect(dual_26.has_value() && dual_26->used_p1689,
                   "scan_file_dual_engine forwards c++26 to clang-scan-deps");

        ctx.expect_eq(runner.recorded.size(), std::size_t{4}, "4 scan commands recorded");
        if (runner.recorded.size() == 4) {
            ctx.expect(has_token(runner.recorded[0].args, "-std=c++23"),
                       "default scan_file_p1689 emits -std=c++23");
            ctx.expect(has_token(runner.recorded[1].args, "-std=c++23"),
                       "empty cxx_standard falls back to -std=c++23");
            ctx.expect(has_token(runner.recorded[2].args, "-std=c++20"),
                       "scan_file_p1689 with c++20 emits -std=c++20");
            ctx.expect(has_token(runner.recorded[3].args, "-std=c++26"),
                       "scan_file_dual_engine with c++26 emits -std=c++26");
        }
    }

    // 7. Windows MSVC ABI scan_file_p1689, clang-cl scan, scan_file_p1689_msvc (mocked),
    //    and UTF-8 BOM tolerance
    {
        auto has_token = [](const std::vector<std::string>& args, std::string_view needle) {
            return std::ranges::find(args, needle) != args.end();
        };

        // UTF-8 BOM in P1689R5 JSON
        const std::string bom_json =
            "\xEF\xBB\xBF{\"version\":1,\"rules\":[{\"provides\":[{\"logical-name\":\"bom.mod\"}]}]}";
        const auto bom_parsed = argo::scanner::parse_p1689_json(bom_json);
        ctx.expect(bom_parsed.has_value() && bom_parsed->exported_module == "bom.mod",
                   "parse_p1689_json strips optional UTF-8 BOM");

        MockScanDepsRunner runner;
        runner.scan_stdout = R"({
            "version": 1,
            "rules": [{
                "provides": [{"logical-name": "win.mod", "is-interface": true}],
                "requires": [{"logical-name": "mod_win"}]
            }]
        })";

        const std::vector<std::string> win_flags = {"/DWIN_MODE"};
        const std::map<std::string, std::string> env_ov = {{"INCLUDE", R"(C:\VS\include)"}};

        // Windows Clang MSVC ABI omits -stdlib=libc++ and uses NUL + forwards env_overrides
        ctx.expect(argo::scanner::scan_file_p1689("src/w.cppm", "clang++.exe", win_flags,
                                                  "clang-scan-deps.exe", runner, "c++23",
                                                  "msvc-stl", env_ov)
                       .has_value(),
                   "scan_file_p1689 with msvc-stl succeeds");
        // clang-cl driver uses /nologo /std:c++23preview /c /FoNUL
        ctx.expect(argo::scanner::scan_file_p1689("src/w.cppm", "clang-cl.exe", win_flags,
                                                  "clang-scan-deps.exe", runner, "c++23",
                                                  "msvc-stl", env_ov)
                       .has_value(),
                   "scan_file_p1689 with clang-cl succeeds");
        // MSVC cl /scanDependencies
        ctx.expect(argo::scanner::scan_file_p1689_msvc("src/w.cppm", R"(C:\VS\cl.exe)", win_flags,
                                                       runner, "c++23", env_ov, true)
                       .has_value(),
                   "scan_file_p1689_msvc succeeds");
        // scan_file_dual_engine auto-routes cl.exe to /scanDependencies without clang-scan-deps
        const std::string cond_src =
            "export module win.mod;\n#ifdef WIN_MODE\nimport mod_win;\n#endif\n";
        const auto msvc_dual = argo::scanner::scan_file_dual_engine(
            "src/w.cppm", cond_src, ScannerMode::Auto, R"(C:\VS\cl.exe)", win_flags, "", runner,
            "c++23", "msvc-stl", env_ov);
        ctx.expect(msvc_dual.has_value() && msvc_dual->used_p1689 && !msvc_dual->warning,
                   "scan_file_dual_engine auto-routes cl.exe to /scanDependencies");

        ctx.expect_eq(runner.recorded.size(), std::size_t{4}, "4 Windows scan commands recorded");
        if (runner.recorded.size() == 4) {
            const auto& win_clang = runner.recorded[0];
            ctx.expect(!has_token(win_clang.args, "-stdlib=libc++"),
                       "msvc-stl scan_file_p1689 omits -stdlib=libc++");
            ctx.expect(has_token(win_clang.args, "NUL"),
                       "msvc-stl scan_file_p1689 uses NUL instead of /dev/null");
            ctx.expect(win_clang.env_overrides.contains("INCLUDE"),
                       "scan_file_p1689 forwards env_overrides");

            const auto& win_ccl = runner.recorded[1];
            ctx.expect(has_token(win_ccl.args, "/std:c++23preview") &&
                           has_token(win_ccl.args, "/FoNUL"),
                       "clang-cl scan_file_p1689 uses MSVC flags and /FoNUL");

            const auto& msvc_cmd = runner.recorded[2];
            ctx.expect(has_token(msvc_cmd.args, "/scanDependencies") &&
                           has_token(msvc_cmd.args, "/TP") &&
                           has_token(msvc_cmd.args, "/std:c++23preview") &&
                           has_token(msvc_cmd.args, "/FoNUL"),
                       "scan_file_p1689_msvc emits /TP /std:c++23preview /scanDependencies /FoNUL");
            ctx.expect(msvc_cmd.env_overrides.contains("INCLUDE"),
                       "scan_file_p1689_msvc forwards env_overrides");

            const auto& dual_msvc = runner.recorded[3];
            ctx.expect(has_token(dual_msvc.args, "/scanDependencies"),
                       "dual-engine cl.exe invoked /scanDependencies directly");
        }
    }

#ifdef _WIN32
    // 8. Live VS 18 MSVC `cl.exe /scanDependencies` and `clang-cl` P1689R5 scanning
    {
        argo::process::NativeProcessRunner live;
        if (const auto vs = argo::toolchain::discover_vs_env(live)) {
            const auto tmp = argo::test::TempDir::create("scan-deps-msvc-live");
            ctx.expect(tmp.has_value(), "created temp dir for live MSVC /scanDependencies test");
            if (tmp) {
                const auto file = tmp->path() / "msvc_cond.cppm";
                const std::string src = "export module msvc.cond:part;\n"
                                        "import std;\n"
                                        "#ifdef USE_EXTRA\n"
                                        "import extra.mod;\n"
                                        "#endif\n";
                ctx.expect(argo::fs::write_text_file(file, src).has_value(),
                           "wrote msvc_cond.cppm");

                const std::vector<std::string> with_def = {"/DUSE_EXTRA"};
                const auto on_res = argo::scanner::scan_file_dual_engine(
                    file, src, ScannerMode::Auto, vs->cl_exe.string(), with_def, "", live, "c++23",
                    "msvc-stl", vs->env_overrides);
                ctx.expect(on_res.has_value() && on_res->used_p1689,
                           "live MSVC /scanDependencies runs with /DUSE_EXTRA");
                if (on_res) {
                    ctx.expect(on_res->deps.is_partition &&
                                   on_res->deps.primary_module == "msvc.cond",
                               "live MSVC P1689R5 detects partition");
                    const bool has_extra = std::ranges::find(on_res->deps.imports, "extra.mod") !=
                                           on_res->deps.imports.end();
                    ctx.expect(has_extra,
                               "live MSVC P1689R5 includes extra.mod when /DUSE_EXTRA is defined");
                }

                const std::vector<std::string> no_def;
                const auto off_res = argo::scanner::scan_file_p1689_msvc(
                    file, vs->cl_exe.string(), no_def, live, "c++23", vs->env_overrides);
                ctx.expect(off_res.has_value(),
                           "live MSVC /scanDependencies runs without /DUSE_EXTRA");
                if (off_res) {
                    const bool has_extra = std::ranges::find(off_res->imports, "extra.mod") !=
                                           off_res->imports.end();
                    ctx.expect(!has_extra,
                               "live MSVC P1689R5 excludes extra.mod when /DUSE_EXTRA is absent");
                }

                // Also live-verify clang-scan-deps with clang-cl.exe
                const auto llvm = argo::toolchain::discover_windows_llvm_tools(vs->install_dir);
                if (!llvm.clang_cl_exe.empty() && !llvm.clang_scan_deps_exe.empty()) {
                    const auto ccl_scan = argo::scanner::scan_file_p1689(
                        file, llvm.clang_cl_exe.string(), with_def,
                        llvm.clang_scan_deps_exe.string(), live, "c++23", "msvc-stl",
                        vs->env_overrides);
                    ctx.expect(ccl_scan.has_value() && ccl_scan->is_partition &&
                                   std::ranges::find(ccl_scan->imports, "extra.mod") !=
                                       ccl_scan->imports.end(),
                               "live clang-scan-deps with clang-cl resolves conditional import");
                }
            }
        }
    }
#endif

    return ctx.summary();
}
