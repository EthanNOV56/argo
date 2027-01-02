import std;
import argo.test;
import argo.build;
import argo.fs;
import argo.process;
import argo.process.native;
import argo.toolchain;
import argo.toolchain.clang_cl;
import argo.toolchain.gcc;
import argo.toolchain.msvc;

namespace {

[[nodiscard]] std::expected<std::unique_ptr<argo::toolchain::Toolchain>, std::string>
discover_test_toolchain(argo::process::ProcessRunner& runner) {
    std::string requested;
    if (const char* env = std::getenv("ARGO_TEST_TOOLCHAIN")) {
        requested = env;
    }
#ifdef _WIN32
    if (requested.empty()) {
        requested = "msvc";
    }
    if (requested == "msvc") {
        auto cfg = argo::toolchain::discover_msvc_config(runner);
        if (!cfg) {
            return std::unexpected(cfg.error());
        }
        return std::make_unique<argo::toolchain::MsvcToolchain>(std::move(*cfg));
    }
    if (requested == "clang-cl" || requested == "clang_cl") {
        auto cfg = argo::toolchain::discover_clang_cl_config(runner);
        if (!cfg) {
            return std::unexpected(cfg.error());
        }
        return std::make_unique<argo::toolchain::ClangClToolchain>(std::move(*cfg));
    }
    if (requested == "clang") {
        auto cfg = argo::toolchain::discover_clang_config();
        if (!cfg) {
            return std::unexpected(cfg.error());
        }
        return std::make_unique<argo::toolchain::ClangToolchain>(std::move(*cfg));
    }
    return std::unexpected("unsupported ARGO_TEST_TOOLCHAIN: " + requested);
#else
    (void)runner;
    if (!requested.empty() && requested != "clang") {
        return std::unexpected("unsupported ARGO_TEST_TOOLCHAIN on POSIX: " + requested);
    }
    auto cfg = argo::toolchain::discover_clang_config();
    if (!cfg) {
        return std::unexpected(cfg.error());
    }
    return std::make_unique<argo::toolchain::ClangToolchain>(std::move(*cfg));
#endif
}

} // namespace

int main() {
    argo::test::Context ctx;
    argo::process::NativeProcessRunner runner;

    auto tc_res = discover_test_toolchain(runner);
    ctx.expect(tc_res.has_value(),
               tc_res ? "discovered toolchain for E2E tests" : tc_res.error());
    if (!tc_res) {
        return ctx.summary();
    }
    const argo::toolchain::Toolchain& clang_tc = **tc_res;

    // 1. Compiled build.cpp emitting argo:define + argo:include-dir (generated header in OUT_DIR)
    //    + incremental cache hit on second build
    {
        const auto tmp = argo::test::TempDir::create("e2e-build-script");
        ctx.expect(tmp.has_value(), "created build.cpp E2E temp dir");
        if (tmp) {
            const auto root = tmp->path();
            ctx.expect(argo::fs::create_directories(root / "src").has_value(), "mkdir src");
            ctx.expect(
                argo::fs::write_text_file(root / "Argo.toml",
                                          "[package]\nname = \"bs-demo\"\nversion = \"0.1.0\"\n"
                                          "edition = \"23\"\n")
                    .has_value(),
                "wrote Argo.toml");
            ctx.expect(argo::fs::write_text_file(
                           root / "build.cpp",
                           "import std;\n"
                           "int main() {\n"
                           "    const char* out_dir = std::getenv(\"OUT_DIR\");\n"
                           "    if (!out_dir) return 2;\n"
                           "    std::filesystem::path hdr = std::filesystem::path(out_dir) / "
                           "\"gen.hpp\";\n"
                           "    std::ofstream f(hdr);\n"
                           "    f << \"#pragma once\\nconstexpr int kGenValue = 42;\\n\";\n"
                           "    std::println(\"argo:rerun-if-changed=build.cpp\");\n"
                           "    std::println(\"argo:define=FROM_BUILD_CPP=42\");\n"
                           "    std::println(\"argo:include-dir={}\", out_dir);\n"
                           "    return 0;\n"
                           "}\n")
                           .has_value(),
                       "wrote build.cpp");
            ctx.expect(argo::fs::write_text_file(
                           root / "src" / "main.cpp",
                           "#include \"gen.hpp\"\n"
                           "import std;\n"
                           "int main() {\n"
                           "    return (FROM_BUILD_CPP == 42 && kGenValue == 42) ? 0 : 1;\n"
                           "}\n")
                           .has_value(),
                       "wrote src/main.cpp consuming build.cpp define + OUT_DIR header");

            const std::vector<std::string> no_args;
            const auto exit1 = argo::build::run_project(root, argo::toolchain::BuildProfile::Debug,
                                                        no_args, clang_tc, runner, 4);
            ctx.expect(exit1.has_value() && *exit1 == 0,
                       "build.cpp define + generated OUT_DIR header compiled and exited 0");

            // Second build must hit both .build_script.cache and build caches cleanly!
            const auto built2 = argo::build::build_project(
                root, argo::toolchain::BuildProfile::Debug, clang_tc, runner, 4);
            ctx.expect(built2.has_value() && !built2->rebuilt,
                       "second build with build.cpp is a clean incremental cache hit");
        }
    }

    // 2. Examples (`examples/demo.cpp`) via run_example + Benchmarks (`benches/fast.cpp`) via
    // bench_project
    {
        const auto tmp = argo::test::TempDir::create("e2e-examples-benches");
        ctx.expect(tmp.has_value(), "created examples/benches temp dir");
        if (tmp) {
            const auto root = tmp->path();
            ctx.expect(argo::fs::create_directories(root / "src").has_value(), "mkdir src");
            ctx.expect(argo::fs::create_directories(root / "examples").has_value(),
                       "mkdir examples");
            ctx.expect(argo::fs::create_directories(root / "benches").has_value(), "mkdir benches");

            ctx.expect(
                argo::fs::write_text_file(root / "Argo.toml",
                                          "[package]\nname = \"eb-demo\"\nversion = \"0.1.0\"\n"
                                          "edition = \"23\"\n")
                    .has_value(),
                "wrote Argo.toml");
            ctx.expect(argo::fs::write_text_file(root / "src" / "lib.cppm",
                                                 "export module eb;\n"
                                                 "export int square(int x) { return x * x; }\n")
                           .has_value(),
                       "wrote src/lib.cppm");
            ctx.expect(argo::fs::write_text_file(root / "examples" / "demo.cpp",
                                                 "import eb;\n"
                                                 "int main() { return square(6) == 36 ? 0 : 1; }\n")
                           .has_value(),
                       "wrote examples/demo.cpp");
            ctx.expect(
                argo::fs::write_text_file(root / "benches" / "fast.cpp",
                                          "import eb;\n"
                                          "int main() {\n"
                                          "    int acc = 0;\n"
                                          "    for (int i = 0; i < 1000; ++i) acc += square(i);\n"
                                          "    return acc > 0 ? 0 : 1;\n"
                                          "}\n")
                    .has_value(),
                "wrote benches/fast.cpp");

            const std::vector<std::string> no_args;
            const auto ex_code = argo::build::run_example(
                root, argo::toolchain::BuildProfile::Debug, "demo", no_args, clang_tc, runner, 4);
            ctx.expect(ex_code.has_value() && *ex_code == 0,
                       "examples/demo.cpp built & executed cleanly via run_example");

            const auto b_sum = argo::build::bench_project(root, "", no_args, clang_tc, runner, 4);
            ctx.expect(b_sum.has_value() && b_sum->passed == 1 && b_sum->failed == 0,
                       "benches/fast.cpp compiled in Release & ran cleanly via bench_project");
        }
    }

    // 3. Optional live `[build].pkg_config = ["zlib"]` end-to-end compile & link check
    {
        argo::process::CommandSpec probe;
        probe.args = {"pkg-config", "--exists", "zlib"};
        probe.capture_output = true;
        const auto has_zlib = runner.run(probe);
        if (has_zlib && has_zlib->exit_code == 0) {
            const auto tmp = argo::test::TempDir::create("e2e-pkgconfig");
            ctx.expect(tmp.has_value(), "created pkg-config temp dir");
            if (tmp) {
                const auto root = tmp->path();
                ctx.expect(argo::fs::create_directories(root / "src").has_value(), "mkdir src");
                ctx.expect(argo::fs::write_text_file(
                               root / "Argo.toml",
                               "[package]\nname = \"z-demo\"\nversion = \"0.1.0\"\n"
                               "edition = \"23\"\n\n[build]\npkg_config = [\"zlib\"]\n")
                               .has_value(),
                           "wrote Argo.toml with pkg_config = [\"zlib\"]");
                ctx.expect(argo::fs::write_text_file(
                               root / "src" / "main.cpp",
                               "#include <zlib.h>\n"
                               "int main() { return zlibVersion() != nullptr ? 0 : 1; }\n")
                               .has_value(),
                           "wrote main.cpp calling zlibVersion()");

                const std::vector<std::string> no_args;
                const auto code = argo::build::run_project(
                    root, argo::toolchain::BuildProfile::Debug, no_args, clang_tc, runner, 4);
                ctx.expect(code.has_value() && *code == 0,
                           "pkg-config zlib program compiled, linked, and exited 0");
            }
        }
    }

    // 4. install_project_ext (--path) -> list_installed_packages -> uninstall_packages lifecycle
    {
        const auto tmp = argo::test::TempDir::create("e2e-install-uninstall");
        ctx.expect(tmp.has_value(), "created install/uninstall temp dir");
        if (tmp) {
            const auto proj = tmp->path() / "tool-pkg";
            const auto prefix = tmp->path() / "prefix";
            ctx.expect(argo::fs::create_directories(proj / "src").has_value(), "mkdir proj/src");
            ctx.expect(
                argo::fs::write_text_file(proj / "Argo.toml",
                                          "[package]\nname = \"my-tool\"\nversion = \"0.3.0\"\n"
                                          "edition = \"23\"\n")
                    .has_value(),
                "wrote tool Argo.toml");
            ctx.expect(argo::fs::write_text_file(
                           proj / "src" / "main.cpp",
                           "import std;\nint main() { std::println(\"ok\"); return 0; }\n")
                           .has_value(),
                       "wrote tool main.cpp");

            argo::build::InstallRequest req;
            req.path = proj;
            req.install_root = prefix;
            const auto inst =
                argo::build::install_project_ext(tmp->path(), req, clang_tc, runner, 4);
            ctx.expect(inst.has_value() && inst->size() == 1,
                       "install_project_ext installed 1 bin");

            const auto listed = argo::build::list_installed_packages(prefix);
            ctx.expect(listed.has_value() && listed->installs.size() == 1 &&
                           listed->installs[0].name == "my-tool",
                       ".argo-crates.toml tracks installed my-tool");

            // Duplicate install without --force must fail cleanly
            const auto dup =
                argo::build::install_project_ext(tmp->path(), req, clang_tc, runner, 4);
            ctx.expect(!dup.has_value(), "duplicate install without --force is rejected");

            // Uninstall removes binary and clears .argo-crates.toml
            const std::vector<std::string> to_rm = {"my-tool"};
            const auto rm = argo::build::uninstall_packages(prefix, to_rm);
            ctx.expect(rm.has_value() && rm->size() == 1, "uninstall_packages removed my-tool");

            const auto bin_exists =
                argo::fs::exists(prefix / "bin" / ("my-tool" + std::string(clang_tc.exe_extension())));
            ctx.expect(bin_exists.has_value() && !*bin_exists,
                       "installed binary deleted from disk");

            const auto listed_after = argo::build::list_installed_packages(prefix);
            ctx.expect(listed_after.has_value() && listed_after->installs.empty(),
                       ".argo-crates.toml empty after uninstall");
        }
    }

    // 5. Optional live GccToolchain end-to-end build & run smoke test
    if (const auto gcc_cfg = argo::toolchain::discover_gcc_config(); gcc_cfg) {
        const auto tmp = argo::test::TempDir::create("e2e-gcc-build");
        ctx.expect(tmp.has_value(), "created GCC E2E temp dir");
        if (tmp) {
            const auto root = tmp->path();
            ctx.expect(argo::fs::create_directories(root / "src").has_value(), "mkdir src");
            ctx.expect(
                argo::fs::write_text_file(root / "Argo.toml",
                                          "[package]\nname = \"gcc-app\"\nversion = \"0.1.0\"\n"
                                          "edition = \"23\"\n")
                    .has_value(),
                "wrote gcc-app Argo.toml");
            ctx.expect(argo::fs::write_text_file(root / "src" / "math.cppm",
                                                 "export module gmath;\n"
                                                 "export int triple(int x) { return x * 3; }\n")
                           .has_value(),
                       "wrote src/math.cppm");
            ctx.expect(
                argo::fs::write_text_file(root / "src" / "main.cpp",
                                          "import std;\n"
                                          "import gmath;\n"
                                          "int main() { return triple(14) == 42 ? 0 : 1; }\n")
                    .has_value(),
                "wrote src/main.cpp");

            const argo::toolchain::GccToolchain gcc_tc(*gcc_cfg);
            const std::vector<std::string> no_args;
            const auto gcc_code = argo::build::run_project(
                root, argo::toolchain::BuildProfile::Debug, no_args, gcc_tc, runner, 4);
            ctx.expect(gcc_code.has_value() && *gcc_code == 0,
                       "GccToolchain built and executed C++23 module project cleanly");
        }
    }

    return ctx.summary();
}
