import std;
import argo.test;
import argo.build;
import argo.cmd.scaffold;
import argo.fs;
import argo.process;
import argo.toolchain;

namespace {

class FakeProcessRunner final : public argo::process::ProcessRunner {
  public:
    std::mutex mtx;
    int next_exit_code = 0;
    std::vector<argo::process::CommandSpec> recorded;

    [[nodiscard]] std::expected<argo::process::ProcessResult, std::string>
    run(const argo::process::CommandSpec& spec) override {
        std::scoped_lock lock(mtx);
        recorded.push_back(spec);
        return argo::process::ProcessResult{next_exit_code, {}};
    }
};

} // namespace

int main() {
    argo::test::Context ctx;
    using argo::toolchain::BuildProfile;
    using argo::toolchain::ClangConfig;
    using argo::toolchain::ClangToolchain;

    auto tmp = argo::test::TempDir::create("test_cmd");
    ctx.expect(tmp.has_value(), "TempDir created for test_cmd_test");
    if (!tmp) {
        return ctx.summary();
    }

    // 1. Mock unit tests (fast)
    {
        const ClangToolchain fake_tc(
            ClangConfig{"clang++-21", "/usr/lib/llvm-21/share/libc++/v1/std.cppm", "", false});
        FakeProcessRunner fake;

        // Missing Argo.toml fails
        ctx.expect(!argo::build::test_project(tmp->path() / "missing", BuildProfile::Debug, "",
                                              fake_tc, fake)
                        .has_value(),
                   "test_project fails without Argo.toml");

        // Package without tests/ succeeds with 0 passed, 0 failed
        const auto no_tests = tmp->path() / "no_tests_app";
        ctx.expect(argo::cmd::new_project(no_tests, argo::cmd::ProjectKind::Lib).has_value(),
                   "scaffold no_tests_app");
        const auto empty_sum =
            argo::build::test_project(no_tests, BuildProfile::Debug, "", fake_tc, fake);
        ctx.expect(empty_sum.has_value(), "test_project succeeds with no tests/ dir");
        if (empty_sum) {
            ctx.expect_eq(empty_sum->passed, 0, "0 passed when no tests");
            ctx.expect_eq(empty_sum->failed, 0, "0 failed when no tests");
        }

        // Test importing unknown module fails cleanly
        const auto bad_imp = tmp->path() / "bad_test_imp";
        ctx.expect(argo::cmd::new_project(bad_imp, argo::cmd::ProjectKind::Lib).has_value(),
                   "scaffold bad_test_imp");
        ctx.expect(argo::fs::create_directories(bad_imp / "tests").has_value(), "create tests/");
        ctx.expect(argo::fs::write_text_file(bad_imp / "tests" / "bad_test.cpp",
                                             "import nonexistent.mod;\nint main() { return 0; }\n")
                       .has_value(),
                   "write bad_test.cpp");
        FakeProcessRunner bad_fake;
        const auto bad_res =
            argo::build::test_project(bad_imp, BuildProfile::Debug, "", fake_tc, bad_fake);
        ctx.expect(!bad_res.has_value(), "test importing unknown module fails");
        if (!bad_res) {
            ctx.expect(bad_res.error().contains("nonexistent.mod"),
                       "error mentions unknown module name");
        }

        // Decoupled lib-only build: `test_project` on a Bin package skips compiling `src/main.cpp`
        // and skips linking the main binary!
        const auto skip_main_proj = tmp->path() / "skip_main_app";
        ctx.expect(argo::cmd::new_project(skip_main_proj, argo::cmd::ProjectKind::Bin).has_value(),
                   "scaffold skip_main_app");
        FakeProcessRunner skip_fake;
        const auto skip_res =
            argo::build::test_project(skip_main_proj, BuildProfile::Debug, "", fake_tc, skip_fake);
        ctx.expect(skip_res.has_value(), "test_project skips main.cpp on Bin package");
        bool saw_main_cpp = false;
        for (const auto& cmd : skip_fake.recorded) {
            for (const auto& arg : cmd.args) {
                if (arg.ends_with("main.cpp")) {
                    saw_main_cpp = true;
                }
            }
        }
        ctx.expect(!saw_main_cpp, "test_project never compiles src/main.cpp");
    }

    // 2. Real Clang 21 end-to-end `argo test` on a binary + module project!
    {
        auto cfg = argo::toolchain::discover_clang_config();
        ctx.expect(cfg.has_value(), "discover local Clang 21 config for E2E test_project");
        if (cfg) {
            const ClangToolchain real_tc(std::move(*cfg));
            argo::process::StdSystemRunner real_runner;

            const auto proj = tmp->path() / "calc_app";
            ctx.expect(argo::cmd::new_project(proj, argo::cmd::ProjectKind::Bin).has_value(),
                       "scaffold calc_app (Bin)");
            // Add a library module imported by both main.cpp and tests/*.cpp
            ctx.expect(argo::fs::write_text_file(
                           proj / "src" / "math.cppm",
                           "export module calc.math;\n"
                           "export namespace calc { int mul(int a, int b) { return a * b; } }\n")
                           .has_value(),
                       "write src/math.cppm");
            ctx.expect(argo::fs::create_directories(proj / "tests").has_value(), "create tests/");
            ctx.expect(
                argo::fs::write_text_file(proj / "tests" / "pass_test.cpp",
                                          "import std;\n"
                                          "import calc.math;\n"
                                          "int main() { return calc::mul(6, 7) == 42 ? 0 : 1; }\n")
                    .has_value(),
                "write tests/pass_test.cpp");
            ctx.expect(
                argo::fs::write_text_file(proj / "tests" / "fail_test.cpp",
                                          "import calc.math;\n"
                                          "int main() { return calc::mul(2, 2) == 5 ? 0 : 3; }\n")
                    .has_value(),
                "write tests/fail_test.cpp");

            // Run all tests (verifies main.cpp is NOT linked into tests -> no duplicate `main`!)
            const auto all_sum =
                argo::build::test_project(proj, BuildProfile::Debug, "", real_tc, real_runner);
            ctx.expect(all_sum.has_value(), "real test_project runs both tests cleanly");
            if (all_sum) {
                ctx.expect_eq(all_sum->results.size(), std::size_t{2}, "ran 2 tests");
                ctx.expect_eq(all_sum->passed, 1, "1 test passed");
                ctx.expect_eq(all_sum->failed, 1, "1 test failed");
            }

            // Run with filter "pass" -> only pass_test runs and passes!
            const auto filtered =
                argo::build::test_project(proj, BuildProfile::Debug, "pass", real_tc, real_runner);
            ctx.expect(filtered.has_value(), "filtered test_project succeeds");
            if (filtered) {
                ctx.expect_eq(filtered->results.size(), std::size_t{1}, "filter ran 1 test");
                ctx.expect_eq(filtered->passed, 1, "filtered test passed");
                ctx.expect_eq(filtered->failed, 0, "0 failures when filtering for pass");
                if (filtered->results.size() == 1) {
                    ctx.expect_eq(filtered->results[0].name, std::string("pass_test"),
                                  "matched test name is pass_test");
                }
            }
        }
    }

    return ctx.summary();
}
