import std;
import argo.build;
import argo.fs;
import argo.json;
import argo.process;
import argo.process.native;
import argo.test;
import argo.toolchain;
import argo.toolchain.clang_cl;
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

class CountingNativeRunner final : public argo::process::ProcessRunner {
  public:
    argo::process::NativeProcessRunner inner;
    std::mutex mtx;
    std::size_t user_compile_calls = 0;

    [[nodiscard]] std::expected<argo::process::ProcessResult, std::string>
    run(const argo::process::CommandSpec& spec) override {
        bool is_compile = false;
        bool is_user_unit = false;
        for (const auto& arg : spec.args) {
            if (arg == "-c" || arg == "/c" || arg == "--precompile" || arg == "/interface" ||
                arg == "/internalPartition" || arg.starts_with("-fmodule-output=") ||
                arg.starts_with("/ifcOutput")) {
                is_compile = true;
            }
            if (arg.ends_with(".cppm") || arg.ends_with(".cpp") || arg.ends_with(".c")) {
                if (!arg.ends_with("std.cppm") && !arg.ends_with("std.cc") &&
                    !arg.ends_with("std.ixx")) {
                    is_user_unit = true;
                }
            }
        }
        if (is_compile && is_user_unit) {
            std::scoped_lock lock(mtx);
            ++user_compile_calls;
        }
        return inner.run(spec);
    }
};

} // namespace

int main() {
    argo::test::Context ctx;

    auto tmp = argo::test::TempDir::create("e2e-v05");
    ctx.expect(tmp.has_value(), "create temp dir for e2e_v05_test");
    if (!tmp) {
        return ctx.summary();
    }

    argo::process::NativeProcessRunner runner;
    auto tc_res = discover_test_toolchain(runner);
    ctx.expect(tc_res.has_value(), tc_res ? "discover toolchain" : tc_res.error());
    if (!tc_res) {
        return ctx.summary();
    }
    const argo::toolchain::Toolchain& tc = **tc_res;

    // 1. [features] + #ifdef ARGO_FEATURE_EXTRA conditional module import via P1689R5
    {
        const auto proj = tmp->path() / "feat_demo";
        ctx.expect(argo::fs::create_directories(proj / "src").has_value(), "create feat_demo/src");
        ctx.expect(argo::fs::write_text_file(proj / "Argo.toml", "[package]\n"
                                                                 "name = \"feat_demo\"\n"
                                                                 "version = \"0.1.0\"\n"
                                                                 "edition = \"23\"\n"
                                                                 "\n"
                                                                 "[features]\n"
                                                                 "default = [\"base\"]\n"
                                                                 "base = []\n"
                                                                 "extra = []\n")
                       .has_value(),
                   "write feat_demo/Argo.toml");
        ctx.expect(argo::fs::write_text_file(proj / "src" / "extra.cppm",
                                             "export module feat_demo.extra;\n"
                                             "export int extra_bonus() { return 30; }\n")
                       .has_value(),
                   "write extra.cppm");
        ctx.expect(argo::fs::write_text_file(proj / "src" / "main.cpp",
                                             "import std;\n"
                                             "#ifdef ARGO_FEATURE_EXTRA\n"
                                             "import feat_demo.extra;\n"
                                             "#endif\n"
                                             "int main() {\n"
                                             "    int v = 0;\n"
                                             "#ifdef ARGO_FEATURE_BASE\n"
                                             "    v += 10;\n"
                                             "#endif\n"
                                             "#ifdef ARGO_FEATURE_EXTRA\n"
                                             "    v += extra_bonus();\n"
                                             "#endif\n"
                                             "    return v;\n"
                                             "}\n")
                       .has_value(),
                   "write feat_demo/src/main.cpp");

        const std::vector<std::string> no_args;
        {
            argo::build::BuildExecOptions exec;
            auto rc = argo::build::run_project(proj, argo::toolchain::BuildProfile::Debug, no_args,
                                               tc, runner, 2, "", exec);
            ctx.expect(rc.has_value(), "feat_demo default features run succeeds");
            if (rc) {
                ctx.expect_eq(*rc, 10, "default feature 'base' yields exit code 10");
            }
        }
        {
            argo::build::BuildExecOptions exec;
            exec.feature_selection.no_default_features = true;
            auto rc = argo::build::run_project(proj, argo::toolchain::BuildProfile::Debug, no_args,
                                               tc, runner, 2, "", exec);
            ctx.expect(rc.has_value(), "feat_demo --no-default-features run succeeds");
            if (rc) {
                ctx.expect_eq(*rc, 0, "--no-default-features yields exit code 0");
            }
        }
        {
            argo::build::BuildExecOptions exec;
            exec.feature_selection.requested_features = {"extra"};
            auto rc = argo::build::run_project(proj, argo::toolchain::BuildProfile::Debug, no_args,
                                               tc, runner, 2, "", exec);
            ctx.expect(rc.has_value(), "feat_demo --features extra run succeeds");
            if (rc) {
                ctx.expect_eq(*rc, 40,
                              "default + --features extra (P1689R5 conditional import) yields 40");
            }
        }
    }

    // 2. Mixed .c C17 + C++23 [lib] crate-type = ["lib", "staticlib", "cdylib"] + --timings
    {
        const auto proj = tmp->path() / "mix_pkg";
        ctx.expect(argo::fs::create_directories(proj / "src").has_value(), "create mix_pkg/src");
        ctx.expect(argo::fs::write_text_file(proj / "Argo.toml",
                                             "[package]\n"
                                             "name = \"mix-pkg\"\n"
                                             "version = \"0.1.0\"\n"
                                             "edition = \"23\"\n"
                                             "\n"
                                             "[lib]\n"
                                             "name = \"mixlib\"\n"
                                             "crate-type = [\"lib\", \"staticlib\", \"cdylib\"]\n")
                       .has_value(),
                   "write mix_pkg/Argo.toml");
        ctx.expect(argo::fs::write_text_file(proj / "src" / "native.c",
                                             "int c_mul(int a, int b) { return a * b; }\n")
                       .has_value(),
                   "write native.c");
        ctx.expect(argo::fs::write_text_file(proj / "src" / "lib.cppm",
                                             "//! Mixed C17 + C++23 library module.\n"
                                             "export module mixlib;\n"
                                             "extern \"C\" int c_mul(int a, int b);\n"
                                             "/// Computes x * 7 using the C17 kernel.\n"
                                             "export int compute_seven(int x) {\n"
                                             "    return c_mul(x, 7);\n"
                                             "}\n")
                       .has_value(),
                   "write lib.cppm");
        ctx.expect(argo::fs::write_text_file(proj / "src" / "main.cpp",
                                             "import mixlib;\n"
                                             "int main() { return compute_seven(6); }\n")
                       .has_value(),
                   "write main.cpp");

        argo::build::BuildExecOptions exec;
        exec.emit_timings = true;
        auto built = argo::build::build_project(proj, argo::toolchain::BuildProfile::Debug, tc,
                                                runner, 2, exec);
        ctx.expect(built.has_value(), "mixed C17 + staticlib + cdylib + timings build succeeds");
        if (built) {
            ctx.expect(built->staticlib_path.has_value(), "staticlib_path populated");
            if (built->staticlib_path) {
                auto bytes = argo::fs::read_text_file(*built->staticlib_path);
                ctx.expect(bytes.has_value() && bytes->starts_with("!<arch>\n"),
                           "staticlib is standalone non-thin ar archive");
            }
            ctx.expect(built->cdylib_path.has_value(), "cdylib_path populated");
            if (built->cdylib_path) {
                auto bytes = argo::fs::read_text_file(*built->cdylib_path);
#ifdef _WIN32
                ctx.expect(bytes.has_value() && bytes->size() > 2 && (*bytes)[0] == 'M' &&
                               (*bytes)[1] == 'Z',
                           "cdylib is valid PE/COFF DLL");
#elif defined(__APPLE__)
                ctx.expect(bytes.has_value() && bytes->size() > 4,
                           "cdylib is non-empty Mach-O dylib");
#else
                ctx.expect(bytes.has_value() && bytes->size() > 4 && (*bytes)[0] == '\x7f' &&
                               (*bytes)[1] == 'E' && (*bytes)[2] == 'L' && (*bytes)[3] == 'F',
                           "cdylib is valid ELF shared library");
#endif
            }
            ctx.expect(built->timings_html_path.has_value(), "timings_html_path populated");
            if (built->timings_html_path) {
                auto html = argo::fs::read_text_file(*built->timings_html_path);
                ctx.expect(html.has_value() && html->find("<svg") != std::string::npos,
                           "argo-timing.html contains inline SVG Gantt");
                auto json_path = built->timings_html_path->parent_path() / "argo-timing.json";
                auto json_txt = argo::fs::read_text_file(json_path);
                ctx.expect(json_txt.has_value(), "argo-timing.json exists");
                if (json_txt) {
                    auto parsed = argo::json::parse_json(*json_txt);
                    ctx.expect(parsed.has_value() && parsed->is_object(),
                               "argo-timing.json parses as valid JSON");
                }
            }
            ctx.expect(built->executable.has_value(), "executable built");
            if (built->executable) {
                argo::process::CommandSpec run_spec;
                run_spec.args = {built->executable->string()};
                run_spec.capture_output = true;
                auto run_res = runner.run(run_spec);
                ctx.expect(run_res.has_value() && run_res->exit_code == 42,
                           "mixed C17 + C++23 binary runs and returns 42");
            }
        }

        // 6. End-to-end argo doc generation on mix_pkg
        auto doc = argo::build::doc::extract_module_docs_from_file(proj / "src" / "lib.cppm", proj);
        ctx.expect(doc.has_value() && doc->module_name == "mixlib", "extract docs from mixlib");
        if (doc) {
            std::vector<argo::build::doc::PackageDocInput> pkgs;
            pkgs.push_back(argo::build::doc::PackageDocInput{
                .package_name = "mix-pkg",
                .version = "0.1.0",
                .description = "Mixed package",
                .modules = {*doc},
            });
            auto gen = argo::build::doc::generate_docs(pkgs, proj / "target" / "doc");
            ctx.expect(gen.has_value() && gen->module_count == 1, "generate_docs writes mixlib");
            if (gen) {
                auto idx = argo::fs::read_text_file(gen->index_html);
                auto jtxt = argo::fs::read_text_file(gen->search_index_json);
                ctx.expect(idx.has_value() && idx->find("mixlib.html") != std::string::npos,
                           "doc index links to mixlib.html");
                ctx.expect(jtxt.has_value() && argo::json::parse_json(*jtxt).has_value(),
                           "doc search-index.json is valid JSON");
            }
        }
    }

    // 3. Native CAS (cas_override = true): cold build -> clean target/ -> 0-compile CAS restore!
    {
        const auto proj = tmp->path() / "cas_pkg";
        const auto cas_cache_root = tmp->path() / "cas_root";
        ctx.expect(argo::fs::create_directories(proj / "src").has_value(), "create cas_pkg/src");
        ctx.expect(argo::fs::write_text_file(proj / "Argo.toml", "[package]\n"
                                                                 "name = \"cas_pkg\"\n"
                                                                 "version = \"0.1.0\"\n"
                                                                 "edition = \"23\"\n")
                       .has_value(),
                   "write cas_pkg/Argo.toml");
        ctx.expect(argo::fs::write_text_file(proj / "src" / "math.cppm",
                                             "export module cas_pkg.math;\n"
                                             "export int square(int x) { return x * x; }\n")
                       .has_value(),
                   "write math.cppm");
        ctx.expect(argo::fs::write_text_file(proj / "src" / "main.cpp",
                                             "import cas_pkg.math;\n"
                                             "int main() { return square(5); }\n")
                       .has_value(),
                   "write cas_pkg/src/main.cpp");

        argo::build::BuildExecOptions cas_exec;
        cas_exec.cas_override = true;
        cas_exec.cache_root = cas_cache_root;

        auto cold = argo::build::build_project(proj, argo::toolchain::BuildProfile::Debug, tc,
                                               runner, 2, cas_exec);
        ctx.expect(cold.has_value(), "cold CAS build succeeds");
        if (cold) {
            ctx.expect(cold->cas_misses >= 2, "cold build records CAS misses");
        }

        // Wipe target/ completely to simulate clean build / branch switch.
        ctx.expect(argo::fs::remove_all(proj / "target").has_value(), "clean cas_pkg/target");

        CountingNativeRunner counting_runner;
        auto warm = argo::build::build_project(proj, argo::toolchain::BuildProfile::Debug, tc,
                                               counting_runner, 2, cas_exec);
        ctx.expect(warm.has_value(), "warm CAS build after clean succeeds");
        if (warm) {
            ctx.expect(warm->cas_hits >= 2, "warm CAS build hits cache for module + source");
            ctx.expect_eq(warm->cas_misses, std::size_t{0}, "warm CAS build has 0 misses");
            ctx.expect_eq(counting_runner.user_compile_calls, std::size_t{0},
                          "0 user compiler invocations on CAS hit");
            if (warm->executable) {
                argo::process::CommandSpec run_spec;
                run_spec.args = {warm->executable->string()};
                run_spec.capture_output = true;
                auto run_res = runner.run(run_spec);
                ctx.expect(run_res.has_value() && run_res->exit_code == 25,
                           "CAS-restored binary executes and returns 25");
            }
        }
    }

    // 4. ThinLTO ([profile.release] lto = "thin") real Release compile & run
    {
        const auto proj = tmp->path() / "lto_pkg";
        ctx.expect(argo::fs::create_directories(proj / "src").has_value(), "create lto_pkg/src");
        ctx.expect(argo::fs::write_text_file(proj / "Argo.toml", "[package]\n"
                                                                 "name = \"lto_pkg\"\n"
                                                                 "version = \"0.1.0\"\n"
                                                                 "edition = \"23\"\n"
                                                                 "\n"
                                                                 "[profile.release]\n"
                                                                 "opt_level = 3\n"
                                                                 "debug = false\n"
                                                                 "lto = \"thin\"\n")
                       .has_value(),
                   "write lto_pkg/Argo.toml");
        ctx.expect(argo::fs::write_text_file(proj / "src" / "calc.cppm",
                                             "export module lto_pkg.calc;\n"
                                             "export int triple(int x) { return x * 3; }\n")
                       .has_value(),
                   "write calc.cppm");
        ctx.expect(argo::fs::write_text_file(proj / "src" / "main.cpp",
                                             "import lto_pkg.calc;\n"
                                             "int main() { return triple(11); }\n")
                       .has_value(),
                   "write lto_pkg/src/main.cpp");

        const std::vector<std::string> no_args;
        auto rc = argo::build::run_project(proj, argo::toolchain::BuildProfile::Release, no_args,
                                           tc, runner, 2);
        ctx.expect(rc.has_value(), "ThinLTO Release compile & run succeeds");
        if (rc) {
            ctx.expect_eq(*rc, 33, "ThinLTO binary returns 33");
        }
    }

    return ctx.summary();
}
