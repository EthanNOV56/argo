import std;
import argo.test;
import argo.build;
import argo.build.plan;
import argo.cmd.scaffold;
import argo.fs;
import argo.process;
import argo.process.native;
import argo.toolchain;
import argo.toolchain.msvc;
import argo.toolchain.clang_cl;

namespace {

[[nodiscard]] std::expected<std::unique_ptr<argo::toolchain::Toolchain>, std::string>
discover_test_toolchain(argo::process::ProcessRunner& runner,
                        bool use_global_std_cache = true) {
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
        cfg->use_global_std_cache = use_global_std_cache;
        return std::make_unique<argo::toolchain::MsvcToolchain>(std::move(*cfg));
    }
    if (requested == "clang-cl" || requested == "clang_cl") {
        auto cfg = argo::toolchain::discover_clang_cl_config(runner);
        if (!cfg) {
            return std::unexpected(cfg.error());
        }
        cfg->use_global_std_cache = use_global_std_cache;
        return std::make_unique<argo::toolchain::ClangClToolchain>(std::move(*cfg));
    }
    if (requested == "clang") {
        auto cfg = argo::toolchain::discover_clang_config();
        if (!cfg) {
            return std::unexpected(cfg.error());
        }
        cfg->use_global_std_cache = use_global_std_cache;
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
    cfg->use_global_std_cache = use_global_std_cache;
    return std::make_unique<argo::toolchain::ClangToolchain>(std::move(*cfg));
#endif
}

class FakeProcessRunner final : public argo::process::ProcessRunner {
  public:
    std::mutex mtx;
    std::vector<argo::process::CommandSpec> recorded;

    [[nodiscard]] std::expected<argo::process::ProcessResult, std::string>
    run(const argo::process::CommandSpec& spec) override {
        std::scoped_lock lock(mtx);
        recorded.push_back(spec);
        return argo::process::ProcessResult{0, {}};
    }
};

} // namespace

int main() {
    argo::test::Context ctx;
    using argo::toolchain::BuildProfile;
    using argo::toolchain::ClangConfig;
    using argo::toolchain::ClangToolchain;

    auto tmp = argo::test::TempDir::create("deps_test");
    ctx.expect(tmp.has_value(), "TempDir created for deps_test");
    if (!tmp) {
        return ctx.summary();
    }

    // 1. Package-level dependency cycle is rejected BEFORE invoking compiler
    {
        const ClangToolchain fake_tc(
            ClangConfig{"clang++-21", "/usr/lib/llvm-21/share/libc++/v1/std.cppm", "", false});
        FakeProcessRunner fake;

        const auto pkg_a = tmp->path() / "cyc_a";
        const auto pkg_b = tmp->path() / "cyc_b";
        ctx.expect(argo::cmd::new_project(pkg_a, argo::cmd::ProjectKind::Lib).has_value(),
                   "scaffold cyc_a");
        ctx.expect(argo::cmd::new_project(pkg_b, argo::cmd::ProjectKind::Lib).has_value(),
                   "scaffold cyc_b");
        ctx.expect(argo::fs::write_text_file(pkg_a / "Argo.toml",
                                             "[package]\nname = \"cyc_a\"\nversion = \"0.1.0\"\n"
                                             "[dependencies]\ncyc_b = { path = \"../cyc_b\" }\n")
                       .has_value(),
                   "cyc_a depends on cyc_b");
        ctx.expect(argo::fs::write_text_file(pkg_b / "Argo.toml",
                                             "[package]\nname = \"cyc_b\"\nversion = \"0.1.0\"\n"
                                             "[dependencies]\ncyc_a = { path = \"../cyc_a\" }\n")
                       .has_value(),
                   "cyc_b depends on cyc_a");

        const auto res = argo::build::build_project(pkg_a, BuildProfile::Debug, fake_tc, fake);
        ctx.expect(!res.has_value(), "package-level cycle fails");
        ctx.expect_eq(fake.recorded.size(), std::size_t{0},
                      "package cycle caught before running compiler");
        if (!res) {
            ctx.expect(res.error().contains("cycle"), "package cycle error mentions cycle");
        }
    }

    // 2. Real end-to-end 3-package transitive chain: app -> mid -> base!
    {
        argo::process::NativeProcessRunner real_runner;
        auto tc_exp = discover_test_toolchain(real_runner);
        ctx.expect(tc_exp.has_value(),
                   tc_exp ? "discover local toolchain for deps E2E"
                          : ("discover local toolchain failed: " + tc_exp.error()));
        if (tc_exp) {
            const argo::toolchain::Toolchain& real_tc = **tc_exp;

            const auto base_dir = tmp->path() / "base_lib";
            const auto mid_dir = tmp->path() / "mid_lib";
            const auto app_dir = tmp->path() / "app_pkg";

            ctx.expect(argo::cmd::new_project(base_dir, argo::cmd::ProjectKind::Lib).has_value(),
                       "scaffold base_lib");
            ctx.expect(argo::cmd::new_project(mid_dir, argo::cmd::ProjectKind::Lib).has_value(),
                       "scaffold mid_lib");
            ctx.expect(argo::cmd::new_project(app_dir, argo::cmd::ProjectKind::Bin).has_value(),
                       "scaffold app_pkg");

            // base_lib exports non-inline function (forces genuine symbol resolution from archive)
            ctx.expect(
                argo::fs::write_text_file(base_dir / "src" / "lib.cppm",
                                          "export module base_lib;\n"
                                          "export namespace base { int base_val(); }\n"
                                          "namespace base { int base_val() { return 20; } }\n")
                    .has_value(),
                "write base_lib/src/lib.cppm");

            // mid_lib depends on base_lib and exports a non-inline function calling
            // base::base_val()
            ctx.expect(
                argo::fs::write_text_file(mid_dir / "Argo.toml",
                                          "[package]\nname = \"mid_lib\"\nversion = \"0.1.0\"\n"
                                          "[dependencies]\nbase_lib = { path = \"../base_lib\" }\n")
                    .has_value(),
                "configure mid_lib -> base_lib");
            ctx.expect(argo::fs::write_text_file(
                           mid_dir / "src" / "lib.cppm",
                           "export module mid_lib;\n"
                           "import base_lib;\n"
                           "export namespace mid { int compute(); }\n"
                           "namespace mid { int compute() { return base::base_val() + 22; } }\n")
                           .has_value(),
                       "write mid_lib/src/lib.cppm");

            // app_pkg depends on mid_lib (transitively pulls in base_lib!)
            ctx.expect(
                argo::fs::write_text_file(app_dir / "Argo.toml",
                                          "[package]\nname = \"app_pkg\"\nversion = \"0.1.0\"\n"
                                          "[dependencies]\nmid_lib = { path = \"../mid_lib\" }\n")
                    .has_value(),
                "configure app_pkg -> mid_lib");
            ctx.expect(
                argo::fs::write_text_file(app_dir / "src" / "main.cpp",
                                          "import std;\n"
                                          "import mid_lib;\n"
                                          "int main() { return mid::compute() == 42 ? 0 : 9; }\n")
                    .has_value(),
                "write app_pkg/src/main.cpp");

            // Add an integration test in app_pkg importing mid_lib too!
            ctx.expect(argo::fs::create_directories(app_dir / "tests").has_value(),
                       "create app_pkg/tests");
            ctx.expect(
                argo::fs::write_text_file(app_dir / "tests" / "dep_test.cpp",
                                          "import mid_lib;\n"
                                          "int main() { return mid::compute() == 42 ? 0 : 5; }\n")
                    .has_value(),
                "write app_pkg/tests/dep_test.cpp");

            // Run the binary!
            const std::vector<std::string> no_args;
            const auto run_res = argo::build::run_project(app_dir, BuildProfile::Debug, no_args,
                                                          real_tc, real_runner);
            ctx.expect(run_res.has_value(),
                       run_res ? "3-package transitive run_project succeeds"
                               : ("3-package transitive run_project failed: " + run_res.error()));
            if (run_res) {
                ctx.expect_eq(*run_res, 0, "app_pkg linked mid_lib + base_lib -> 42!");
            }

            // Static archives were created under target/debug/deps/
            const auto base_archive = real_tc.static_lib_filename("base_lib");
            const auto mid_archive = real_tc.static_lib_filename("mid_lib");
            const auto base_a =
                argo::fs::exists(app_dir / "target" / "debug" / "deps" / base_archive);
            const auto mid_a =
                argo::fs::exists(app_dir / "target" / "debug" / "deps" / mid_archive);
            ctx.expect(base_a.has_value() && *base_a, base_archive + " archive created");
            ctx.expect(mid_a.has_value() && *mid_a, mid_archive + " archive created");

            // Run `argo test` on app_pkg -> also links dependency static libs cleanly!
            const auto test_sum =
                argo::build::test_project(app_dir, BuildProfile::Debug, "", real_tc, real_runner);
            ctx.expect(test_sum.has_value(),
                       test_sum ? "test_project with path deps succeeds"
                                : ("test_project with path deps failed: " + test_sum.error()));
            if (test_sum) {
                ctx.expect_eq(test_sum->passed, 1, "dep_test passed");
                ctx.expect_eq(test_sum->failed, 0, "dep_test had 0 failures");
            }
        }
    }

    // 3. Injective `make_obj_filename` encoding (BUG-005): zero collisions across slashes,
    //    underscores, escape lookalikes, colons, parent-rooted paths, and external paths.
    {
        const auto pkg_root = tmp->path() / "obj_enc_pkg";
        const auto src_dir = pkg_root / "src";

        const std::string o_nested = argo::build::make_obj_filename(src_dir, src_dir / "net" / "io.cpp");
        const std::string o_dunder = argo::build::make_obj_filename(src_dir, src_dir / "net__io.cpp");
        const std::string o_esc_s = argo::build::make_obj_filename(src_dir, src_dir / "net_sio.cpp");
        const std::string o_esc_u = argo::build::make_obj_filename(src_dir, src_dir / "net_uio.cpp");
        const std::string o_parent = argo::build::make_obj_filename(src_dir, pkg_root / "net" / "io.cpp");
        const std::string o_colon = argo::build::make_obj_filename(src_dir, src_dir / "net:io.cpp");
        const std::string o_esc_c = argo::build::make_obj_filename(src_dir, src_dir / "net_cio.cpp");
        const std::string o_ext_a =
            argo::build::make_obj_filename(src_dir, tmp->path() / "ext_a" / "io.cpp");
        const std::string o_ext_b =
            argo::build::make_obj_filename(src_dir, tmp->path() / "ext_b" / "io.cpp");

        ctx.expect_eq(o_nested, std::string("s_snet_sio.cpp.o"), "src/net/io.cpp encoding");
        ctx.expect_eq(o_dunder, std::string("s_snet_u_uio.cpp.o"), "src/net__io.cpp encoding");
        ctx.expect_eq(o_esc_s, std::string("s_snet_usio.cpp.o"), "src/net_sio.cpp encoding");
        ctx.expect_eq(o_esc_u, std::string("s_snet_uuio.cpp.o"), "src/net_uio.cpp encoding");
        ctx.expect_eq(o_parent, std::string("p_snet_sio.cpp.o"), "net/io.cpp parent encoding");
        ctx.expect_eq(o_colon, std::string("s_snet_cio.cpp.o"), "src/net:io.cpp colon encoding");
        ctx.expect_eq(o_esc_c, std::string("s_snet_ucio.cpp.o"), "src/net_cio.cpp encoding");
        ctx.expect(o_ext_a.starts_with("x_s") && o_ext_a.ends_with("_sio.cpp.o"),
                   "external path uses x/<hash>/filename encoding");
        ctx.expect(o_ext_b.starts_with("x_s") && o_ext_b.ends_with("_sio.cpp.o"),
                   "second external path uses x/<hash>/filename encoding");

        const std::set<std::string> unique_objs{
            o_nested, o_dunder, o_esc_s, o_esc_u, o_parent,
            o_colon,  o_esc_c,  o_ext_a, o_ext_b,
        };
        ctx.expect_eq(unique_objs.size(), std::size_t{9},
                      "all 9 adversarial source paths map to distinct object filenames");
        const std::string o_nested_win =
            argo::build::make_obj_filename(src_dir, src_dir / "net" / "io.cpp", ".obj");
        ctx.expect_eq(o_nested_win, std::string("s_snet_sio.cpp.obj"),
                      "make_obj_filename respects custom .obj extension");
    }

    // 4. Build-plan output path uniqueness validation catches colliding module outputs
    {
        const auto coll_pkg = tmp->path() / "mod_collide_pkg";
        ctx.expect(argo::fs::create_directories(coll_pkg / "src").has_value(),
                   "create mod_collide_pkg/src");
        ctx.expect(argo::fs::write_text_file(coll_pkg / "Argo.toml",
                                             "[package]\nname = \"mod_collide_pkg\"\n"
                                             "version = \"0.1.0\"\nedition = \"23\"\n")
                       .has_value(),
                   "write mod_collide_pkg Argo.toml");
        ctx.expect(argo::fs::write_text_file(coll_pkg / "src" / "mod_dot.cppm",
                                             "export module dup.mod;\nexport int a() { return 1; }\n")
                       .has_value(),
                   "write src/mod_dot.cppm");
        ctx.expect(
            argo::fs::write_text_file(coll_pkg / "src" / "mod_under.cppm",
                                      "export module dup__mod;\nexport int b() { return 2; }\n")
                .has_value(),
            "write src/mod_under.cppm");

        const std::set<std::string, std::less<>> ext_mods{"std"};
        const auto plan = argo::build::plan_package_build(coll_pkg, ext_mods);
        ctx.expect(!plan.has_value(), "plan_package_build rejects colliding module output names");
        if (!plan) {
            ctx.expect(plan.error().contains("mod_dot.cppm") &&
                           plan.error().contains("mod_under.cppm"),
                       "collision error names both colliding source paths");
        }
    }

    // 5. Real E2E test: single package with BOTH `src/net/io.cpp` AND `src/net__io.cpp`
    //    compiles concurrently without overwriting each other and links cleanly!
    {
        argo::process::NativeProcessRunner native_runner;
        auto tc_exp = discover_test_toolchain(native_runner);
        ctx.expect(tc_exp.has_value(), "discover local toolchain for injective obj E2E");
        if (tc_exp) {
            const argo::toolchain::Toolchain& real_tc = **tc_exp;
            const std::string obj_ext(real_tc.object_extension());

            const auto inj_dir = tmp->path() / "injective_obj_app";
            ctx.expect(argo::cmd::new_project(inj_dir, argo::cmd::ProjectKind::Bin).has_value(),
                       "scaffold injective_obj_app");
            ctx.expect(argo::fs::create_directories(inj_dir / "src" / "net").has_value(),
                       "create src/net/");
            ctx.expect(argo::fs::write_text_file(inj_dir / "src" / "net" / "io.cpp",
                                                 "int from_dir() { return 19; }\n")
                           .has_value(),
                       "write src/net/io.cpp");
            ctx.expect(argo::fs::write_text_file(inj_dir / "src" / "net__io.cpp",
                                                 "int from_flat() { return 23; }\n")
                           .has_value(),
                       "write src/net__io.cpp");
            ctx.expect(argo::fs::write_text_file(
                           inj_dir / "src" / "main.cpp",
                           "import std;\n"
                           "int from_dir();\n"
                           "int from_flat();\n"
                           "int main() {\n"
                           "    const int sum = from_dir() + from_flat();\n"
                           "    std::println(\"sum={}\", sum);\n"
                           "    return sum == 42 ? 0 : 1;\n"
                           "}\n")
                           .has_value(),
                       "write src/main.cpp calling both from_dir() and from_flat()");

            const auto built = argo::build::build_project(inj_dir, BuildProfile::Debug, real_tc,
                                                          native_runner, /*jobs=*/4);
            ctx.expect(built.has_value(),
                       built ? "build_project succeeds with src/net/io.cpp + src/net__io.cpp"
                             : ("injective_obj_app build failed: " + built.error()));
            if (built && built->executable) {
                const auto obj_dir =
                    inj_dir / "target" / "debug" / "deps" / "injective_obj_app" / "obj";
                const auto dir_obj = argo::fs::exists(obj_dir / ("s_snet_sio.cpp" + obj_ext));
                const auto flat_obj = argo::fs::exists(obj_dir / ("s_snet_u_uio.cpp" + obj_ext));
                ctx.expect(dir_obj.has_value() && *dir_obj,
                           "s_snet_sio.cpp" + obj_ext + " emitted distinctly");
                ctx.expect(flat_obj.has_value() && *flat_obj,
                           "s_snet_u_uio.cpp" + obj_ext + " emitted distinctly");

                argo::process::CommandSpec exec_spec;
                exec_spec.args = {built->executable->string()};
                exec_spec.capture_output = true;
                const auto exec_res = native_runner.run(exec_spec);
                ctx.expect(exec_res.has_value() && exec_res->exit_code == 0,
                           "injective_obj_app exits 0 (from_dir() + from_flat() == 42)");
                if (exec_res) {
                    ctx.expect(exec_res->output.contains("sum=42"),
                               "injective_obj_app prints sum=42");
                }
            }
        }
    }

    return ctx.summary();
}
