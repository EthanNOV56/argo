import std;
import argo.test;
import argo.fs;
import argo.process;
import argo.process.posix;
import argo.scanner;
import argo.scan_deps;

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

    // 2. discover_clang_scan_deps(runner)
    {
        MockScanDepsRunner runner;
        runner.available_tools = {"clang-scan-deps-21", "clang-scan-deps"};
        const auto found = argo::scanner::discover_clang_scan_deps(runner);
        ctx.expect(found.has_value() && *found == "clang-scan-deps-21",
                   "prefers clang-scan-deps-21");

        MockScanDepsRunner fallback;
        fallback.available_tools = {"clang-scan-deps"};
        const auto fb = argo::scanner::discover_clang_scan_deps(fallback);
        ctx.expect(fb.has_value() && *fb == "clang-scan-deps", "falls back to clang-scan-deps");

        MockScanDepsRunner none;
        ctx.expect(!argo::scanner::discover_clang_scan_deps(none).has_value(),
                   "fails cleanly when clang-scan-deps is missing");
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
    }

    // 5. Optional live clang-scan-deps-21 integration check (if installed on host)
    if (const auto live_bin = argo::scanner::discover_clang_scan_deps(); live_bin) {
        const auto tmp = argo::test::TempDir::create("scan-deps-live");
        ctx.expect(tmp.has_value(), "created temp dir for live clang-scan-deps test");
        if (tmp) {
            const auto file = tmp->path() / "cond.cppm";
            const std::string src = "export module demo.cond:part;\n"
                                    "import std;\n"
                                    "#ifdef USE_EXTRA\n"
                                    "import extra.mod;\n"
                                    "#endif\n";
            ctx.expect(argo::fs::write_text_file(file, src).has_value(), "wrote cond.cppm");

            argo::process::PosixProcessRunner posix;
            const std::vector<std::string> with_def = {"-DUSE_EXTRA"};
            const auto r_on = argo::scanner::scan_file_dual_engine(
                file, src, ScannerMode::Auto, "clang++-21", with_def, *live_bin, posix);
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
                file, src, ScannerMode::Auto, "clang++-21", no_def, *live_bin, posix);
            ctx.expect(r_off.has_value() && r_off->used_p1689,
                       "live clang-scan-deps runs without -DUSE_EXTRA");
            if (r_off) {
                const bool has_extra = std::ranges::find(r_off->deps.imports, "extra.mod") !=
                                       r_off->deps.imports.end();
                ctx.expect(!has_extra,
                           "live P1689R5 excludes extra.mod when -DUSE_EXTRA is absent");
            }
        }
    }

    return ctx.summary();
}
