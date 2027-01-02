import std;
import argo.test;
import argo.test.support;
import argo.build.engine;
import argo.build.ops;
import argo.build.plan;
import argo.fs;
import argo.process;
import argo.process.native;
import argo.toolchain;
import argo.toolchain.test_support;

using argo::test::discover_test_toolchain;
using argo::test::FakeProcessRunner;

int main() {
    argo::test::Context ctx;
    using argo::toolchain::BuildProfile;

    auto tmp = argo::test::TempDir::create("build_deps_headers_test");
    ctx.expect(tmp.has_value(), "TempDir created for build_deps_headers_test");
    if (!tmp) {
        return ctx.summary();
    }

    argo::process::NativeProcessRunner real_runner;
    auto tc_exp = discover_test_toolchain(real_runner);
    ctx.expect(tc_exp.has_value(),
               tc_exp ? "discover local toolchain for deps & headers E2E test"
                      : ("discover local toolchain failed: " + tc_exp.error()));
    if (!tc_exp) {
        return ctx.summary();
    }

    const argo::toolchain::Toolchain& real_tc = **tc_exp;
    const std::string bmi_ext(real_tc.module_extension());
    const std::string obj_ext(real_tc.object_extension());
    const auto dep_fmt = real_tc.depfile_format();

    // 9. Bare Git & Bare Path dependencies without Argo.toml (header-only auto-detect +
    //    explicit `sources` glob with `.cc`/`.c` + `defines` + Argo.lock pinning)
    {
        argo::process::NativeProcessRunner bare_runner;
        const auto bare_root = tmp->path() / "bare_deps_e2e";
        const auto cache_root = bare_root / "cache";
        const auto git_hdr_repo = bare_root / "repos" / "mini_json";
        const auto git_src_repo = bare_root / "repos" / "mini_fmt";
        const auto path_hdr_dir = bare_root / "vendor" / "header_only";
        const auto consumer_dir = bare_root / "app";

        auto git_commit_repo = [&](const std::filesystem::path& repo, std::string_view tag_name) {
            auto run_git = [&](std::vector<std::string> args) {
                argo::process::CommandSpec spec;
                spec.args = std::move(args);
                spec.working_dir = repo;
                spec.capture_output = true;
                const auto r = bare_runner.run(spec);
                ctx.expect(r.has_value() && r->exit_code == 0, "git setup cmd ok");
            };
            run_git({"git", "init", "-q"});
            run_git({"git", "config", "user.email", "test@argo.local"});
            run_git({"git", "config", "user.name", "Argo Test"});
            run_git({"git", "add", "."});
            run_git({"git", "commit", "-q", "-m", "init"});
            if (!tag_name.empty()) {
                run_git({"git", "tag", std::string(tag_name)});
            }
        };

        // 9a. Bare header-only Git repo (no Argo.toml, auto-detects `include/`)
        ctx.expect(argo::fs::create_directories(git_hdr_repo / "include").has_value(),
                   "mkdir mini_json/include");
        ctx.expect(argo::fs::write_text_file(
                       git_hdr_repo / "include" / "mini_json.hpp",
                       "#pragma once\ninline int mini_json_answer() { return 20; }\n")
                       .has_value(),
                   "write mini_json.hpp");
        git_commit_repo(git_hdr_repo, "v3.11.3");

        // 9b. Bare compiled Git repo (no Argo.toml, `.cc` + `.c` via `sources` + `defines`)
        ctx.expect(argo::fs::create_directories(git_src_repo / "include").has_value(),
                   "mkdir mini_fmt/include");
        ctx.expect(argo::fs::create_directories(git_src_repo / "src").has_value(),
                   "mkdir mini_fmt/src");
        ctx.expect(argo::fs::create_directories(git_src_repo / "csrc").has_value(),
                   "mkdir mini_fmt/csrc");
        ctx.expect(argo::fs::write_text_file(git_src_repo / "include" / "mini_fmt.hpp",
                                             "#pragma once\nint mini_fmt_value();\n")
                       .has_value(),
                   "write mini_fmt.hpp");
        ctx.expect(argo::fs::write_text_file(git_src_repo / "csrc" / "helper.c",
                                             "int mini_c_add(int a, int b) { return a + b; }\n")
                       .has_value(),
                   "write csrc/helper.c");
        ctx.expect(argo::fs::write_text_file(
                       git_src_repo / "src" / "format.cc",
                       "#include \"mini_fmt.hpp\"\n"
                       "extern \"C\" int mini_c_add(int a, int b);\n"
                       "int mini_fmt_value() { return mini_c_add(MINI_FMT_BASE, 5); }\n")
                       .has_value(),
                   "write src/format.cc");
        git_commit_repo(git_src_repo, "v1.2.0");

        // 9c. Bare Path dep (no Argo.toml, explicit `include_dirs`)
        ctx.expect(argo::fs::create_directories(path_hdr_dir / "hdr").has_value(),
                   "mkdir vendor/header_only/hdr");
        ctx.expect(argo::fs::write_text_file(
                       path_hdr_dir / "hdr" / "vendor_offset.hpp",
                       "#pragma once\ninline int vendor_offset() { return 7; }\n")
                       .has_value(),
                   "write vendor_offset.hpp");

        // 9d. Consumer crate using all 3 bare deps
        ctx.expect(argo::fs::create_directories(consumer_dir / "src").has_value(),
                   "mkdir bare app/src");
        ctx.expect(
            argo::fs::write_text_file(
                consumer_dir / "Argo.toml",
                std::format("[package]\n"
                            "name = \"bare-app\"\n"
                            "version = \"0.1.0\"\n"
                            "edition = \"23\"\n\n"
                            "[dependencies]\n"
                            "mini-json = {{ git = \"{}\", tag = \"v3.11.3\" }}\n"
                            "mini-fmt = {{ git = \"{}\", tag = \"v1.2.0\", "
                            "include_dirs = [\"include\"], "
                            "sources = [\"src/*.cc\", \"csrc/helper.c\"], "
                            "defines = [\"MINI_FMT_BASE=10\"] }}\n"
                            "vendor-hdr = {{ path = \"../vendor/header_only\", "
                            "include_dirs = [\"hdr\"] }}\n",
                            git_hdr_repo.generic_string(), git_src_repo.generic_string()))
                .has_value(),
            "write bare-app Argo.toml");
        ctx.expect(argo::fs::write_text_file(
                       consumer_dir / "src" / "main.cpp",
                       "#include \"mini_json.hpp\"\n"
                       "#include \"mini_fmt.hpp\"\n"
                       "#include \"vendor_offset.hpp\"\n"
                       "int main() {\n"
                       "    int total = mini_json_answer() + mini_fmt_value() + "
                       "vendor_offset();\n"
                       "    return total == 42 ? 0 : 1;\n"
                       "}\n")
                       .has_value(),
                   "write bare-app main.cpp");

        argo::build::BuildExecOptions bare_exec;
        bare_exec.cache_root = cache_root;
        bare_exec.lockfile_dir = consumer_dir;
        bare_exec.write_lockfile = true;

        const std::vector<std::string> no_args;
        const auto run_rc = argo::build::run_project(consumer_dir, BuildProfile::Debug, no_args,
                                                     real_tc, bare_runner, 2, "", bare_exec);
        ctx.expect(run_rc.has_value(),
                   run_rc ? "bare Git/Path deps build & run succeeded"
                          : ("bare deps failed: " + run_rc.error()));
        if (run_rc) {
            ctx.expect_eq(*run_rc, 0, "bare-app computed 20 + (10 + 5) + 7 == 42 and returned 0");
        }

        const auto lock_txt = argo::fs::read_text_file(consumer_dir / "Argo.lock");
        ctx.expect(lock_txt.has_value() && lock_txt->contains("3.11.3") &&
                       lock_txt->contains("1.2.0"),
                   "Argo.lock recorded synthesized versions & git revs for bare deps");
    }

    // 10. Header dependency tracking (BUG-001, BUG-002, BUG-003):
    //     Covers C source, C++ source, leaf `.cppm` (combined), and non-leaf `.cppm`
    //     (precompile + pcm_to_obj) with GMF `#include "config.h"`:
    //     - CAS OFF: unconditional depfile emission, incremental rebuild on header edit,
    //       no-op build #2 (post-compile restat stamp consistency), and failure on delete.
    //     - CAS ON: incremental rebuild on header edit, and refusal to serve stale CAS
    //       hit (both incremental and post-clean) when `config.h` is deleted.
    {
        argo::process::NativeProcessRunner hdr_runner;
        const auto hdr_proj = tmp->path() / "hdr_deps_app";
        const auto hdr_inc_dir = hdr_proj / "include";
        const auto hdr_src_dir = hdr_proj / "src";
        const auto config_h = hdr_inc_dir / "config.h";
        const auto hdr_cas_root = tmp->path() / "hdr_deps_cas_cache";

        ctx.expect(argo::fs::create_directories(hdr_inc_dir).has_value(),
                   "create hdr_deps_app/include");
        ctx.expect(argo::fs::create_directories(hdr_src_dir).has_value(),
                   "create hdr_deps_app/src");
        ctx.expect(argo::fs::write_text_file(hdr_proj / "Argo.toml",
                                             "[package]\n"
                                             "name = \"hdr_deps_app\"\n"
                                             "version = \"0.1.0\"\n"
                                             "edition = \"23\"\n\n"
                                             "[build]\n"
                                             "include_dirs = [\"include\"]\n")
                       .has_value(),
                   "write hdr_deps_app Argo.toml");

        ctx.expect(argo::fs::write_text_file(hdr_src_dir / "c_unit.c",
                                             "#include \"config.h\"\n"
                                             "int c_val(void) { return NUM; }\n")
                       .has_value(),
                   "write c_unit.c");
        ctx.expect(argo::fs::write_text_file(hdr_src_dir / "cpp_unit.cpp",
                                             "#include \"config.h\"\n"
                                             "int cpp_val() { return NUM; }\n")
                       .has_value(),
                   "write cpp_unit.cpp");
        // Leaf module (0 importers -> build_module_combined), exposed via extern "C".
        ctx.expect(argo::fs::write_text_file(
                       hdr_src_dir / "leaf_mod.cppm",
                       "module;\n"
                       "#include \"config.h\"\n"
                       "export module hdr.leaf;\n"
                       "export extern \"C\" int leaf_mod_val() { return NUM; }\n")
                       .has_value(),
                   "write leaf_mod.cppm");
        // Non-leaf module (imported by main.cpp -> precompile_module + compile_pcm_to_obj).
        ctx.expect(argo::fs::write_text_file(hdr_src_dir / "nonleaf_mod.cppm",
                                             "module;\n"
                                             "#include \"config.h\"\n"
                                             "export module hdr.nonleaf;\n"
                                             "export int nonleaf_mod_val() { return NUM; }\n")
                       .has_value(),
                   "write nonleaf_mod.cppm");
        ctx.expect(argo::fs::write_text_file(
                       hdr_src_dir / "main.cpp",
                       "import std;\n"
                       "import hdr.nonleaf;\n"
                       "extern \"C\" int c_val();\n"
                       "int cpp_val();\n"
                       "extern \"C\" int leaf_mod_val();\n"
                       "int main() {\n"
                       "    std::println(\"{},{},{},{}\", c_val(), cpp_val(), "
                       "leaf_mod_val(), nonleaf_mod_val());\n"
                       "    return 0;\n"
                       "}\n")
                       .has_value(),
                   "write hdr_deps_app main.cpp");

        auto write_config_num = [&](int num) {
            const auto prev_mtime = argo::fs::last_write_time(config_h);
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            ctx.expect(argo::fs::write_text_file(
                           config_h, std::format("#pragma once\n#define NUM {}\n", num))
                           .has_value(),
                       std::format("write config.h with NUM={}", num));
            if (prev_mtime) {
                const auto cur_mtime = argo::fs::last_write_time(config_h);
                if (!cur_mtime || *cur_mtime <= *prev_mtime) {
                    std::error_code mtime_ec;
                    std::filesystem::last_write_time(
                        config_h, *prev_mtime + std::chrono::seconds(2), mtime_ec);
                }
            }
        };

        auto run_and_capture = [&](const std::filesystem::path& exe) -> std::string {
            argo::process::CommandSpec spec;
            spec.args = {exe.string()};
            spec.capture_output = true;
            const auto res = hdr_runner.run(spec);
            ctx.expect(res.has_value() && res->exit_code == 0, "hdr_deps_app binary exits 0");
            return res ? res->output : std::string{};
        };

        // --- Phase A: CAS OFF ---
        argo::build::BuildExecOptions cas_off_exec;
        cas_off_exec.cas_override = false;
        cas_off_exec.write_lockfile = false;

        write_config_num(1);
        const auto off_build1 = argo::build::build_project(hdr_proj, BuildProfile::Debug, real_tc,
                                                           hdr_runner, 2, cas_off_exec);
        ctx.expect(off_build1.has_value() && off_build1->executable.has_value(),
                   "CAS OFF initial build succeeds");
        if (off_build1 && off_build1->executable) {
            ctx.expect(run_and_capture(*off_build1->executable).contains("1,1,1,1"),
                       "CAS OFF build #1 outputs 1,1,1,1");
        }

        // Verify unconditional depfile emission for all 4 TU kinds (BUG-001 + BUG-002).
        const auto dep_pkg_dir = hdr_proj / "target" / "debug" / "deps" / "hdr_deps_app";
        const auto c_dep = argo::build::depfile_path_for(
            dep_pkg_dir / "obj" /
                argo::build::make_obj_filename(hdr_proj / "src", hdr_proj / "src" / "c_unit.c",
                                               obj_ext),
            dep_fmt);
        const auto cpp_dep = argo::build::depfile_path_for(
            dep_pkg_dir / "obj" /
                argo::build::make_obj_filename(hdr_proj / "src", hdr_proj / "src" / "cpp_unit.cpp",
                                               obj_ext),
            dep_fmt);
        const auto leaf_dep = argo::build::depfile_path_for(
            dep_pkg_dir / "obj" / ("hdr__leaf" + obj_ext), dep_fmt);
        const auto nonleaf_dep =
            (real_tc.toolchain_id() == "msvc")
                ? argo::build::depfile_path_for(dep_pkg_dir / "obj" / ("hdr__nonleaf" + obj_ext),
                                                dep_fmt)
                : argo::build::depfile_path_for(dep_pkg_dir / "pcm" / ("hdr__nonleaf" + bmi_ext),
                                                dep_fmt);
        ctx.expect(argo::fs::exists(c_dep).value_or(false), "CAS OFF emitted C depfile");
        ctx.expect(argo::fs::exists(cpp_dep).value_or(false), "CAS OFF emitted C++ depfile");
        ctx.expect(argo::fs::exists(leaf_dep).value_or(false),
                   "CAS OFF emitted leaf module depfile");
        ctx.expect(argo::fs::exists(nonleaf_dep).value_or(false),
                   "CAS OFF emitted non-leaf module depfile");

        // Immediate no-op build invokes 0 commands (post-compile restat stamp matches!).
        {
            FakeProcessRunner noop_hdr;
            const auto off_noop = argo::build::build_project(hdr_proj, BuildProfile::Debug, real_tc,
                                                             noop_hdr, 2, cas_off_exec);
            ctx.expect(off_noop.has_value(), "CAS OFF no-op build succeeds");
            ctx.expect_eq(noop_hdr.recorded.size(), std::size_t{0},
                          "CAS OFF no-op build runs 0 commands (restat stamp consistent)");
        }

        // Modify config.h -> NUM 2 -> incremental build must recompile ALL 4 TU kinds!
        write_config_num(2);
        const auto off_build2 = argo::build::build_project(hdr_proj, BuildProfile::Debug, real_tc,
                                                           hdr_runner, 2, cas_off_exec);
        ctx.expect(off_build2.has_value() && off_build2->executable.has_value(),
                   "CAS OFF incremental build after header edit succeeds");
        if (off_build2 && off_build2->executable) {
            ctx.expect(off_build2->rebuilt, "CAS OFF incremental build marks rebuilt == true");
            ctx.expect(run_and_capture(*off_build2->executable).contains("2,2,2,2"),
                       "CAS OFF incremental build outputs 2,2,2,2 across all 4 TU kinds");
        }

        // Delete config.h -> incremental build with CAS OFF MUST FAIL (BUG-003)!
        {
            std::error_code rm_ec;
            std::filesystem::remove(config_h, rm_ec);
            ctx.expect(!rm_ec, "deleted config.h for CAS OFF invalidation check");
            const auto off_deleted = argo::build::build_project(
                hdr_proj, BuildProfile::Debug, real_tc, hdr_runner, 2, cas_off_exec);
            ctx.expect(!off_deleted.has_value(),
                       "CAS OFF incremental build fails when config.h is deleted");
        }

        // --- Phase B: CAS ON ---
        ctx.expect(argo::build::clean_project(hdr_proj).has_value(),
                   "clean hdr_deps_app before CAS ON phase");
        argo::build::BuildExecOptions cas_on_exec;
        cas_on_exec.cas_override = true;
        cas_on_exec.cache_root = hdr_cas_root;
        cas_on_exec.write_lockfile = false;

        write_config_num(1);
        const auto on_build1 = argo::build::build_project(hdr_proj, BuildProfile::Debug, real_tc,
                                                          hdr_runner, 2, cas_on_exec);
        ctx.expect(on_build1.has_value() && on_build1->executable.has_value(),
                   "CAS ON initial build succeeds");
        if (on_build1 && on_build1->executable) {
            ctx.expect(run_and_capture(*on_build1->executable).contains("1,1,1,1"),
                       "CAS ON build #1 outputs 1,1,1,1");
        }

        // Modify config.h -> NUM 3 -> incremental build with CAS ON must output 3,3,3,3!
        write_config_num(3);
        const auto on_build2 = argo::build::build_project(hdr_proj, BuildProfile::Debug, real_tc,
                                                          hdr_runner, 2, cas_on_exec);
        ctx.expect(on_build2.has_value() && on_build2->executable.has_value(),
                   "CAS ON incremental build after header edit succeeds");
        if (on_build2 && on_build2->executable) {
            ctx.expect(on_build2->rebuilt, "CAS ON incremental build marks rebuilt == true");
            ctx.expect(run_and_capture(*on_build2->executable).contains("3,3,3,3"),
                       "CAS ON incremental build outputs 3,3,3,3 across all 4 TU kinds");
        }

        // Delete config.h -> incremental build with CAS ON MUST FAIL (no stale CAS hit)!
        {
            std::error_code rm_ec;
            std::filesystem::remove(config_h, rm_ec);
            ctx.expect(!rm_ec, "deleted config.h for CAS ON invalidation check");
            const auto on_deleted = argo::build::build_project(
                hdr_proj, BuildProfile::Debug, real_tc, hdr_runner, 2, cas_on_exec);
            ctx.expect(!on_deleted.has_value(),
                       "CAS ON incremental build fails when config.h is deleted");

            // Even after `clean_project` removes local depfiles, CAS must NOT serve a
            // stale hit when `config.h` is missing on disk!
            ctx.expect(argo::build::clean_project(hdr_proj).has_value(),
                       "clean hdr_deps_app while config.h is deleted");
            const auto on_clean_deleted = argo::build::build_project(
                hdr_proj, BuildProfile::Debug, real_tc, hdr_runner, 2, cas_on_exec);
            ctx.expect(!on_clean_deleted.has_value(),
                       "CAS ON post-clean build fails when config.h is deleted");
        }
    }

    // 12. Issue #10: Declarative `[lints.cxx]` (`conversion = "deny"`) + third-party
    //     system header isolation (`-isystem` / `/external:I`):
    //     - External bare-path dep header with `int x = 3.14;` compiles cleanly, while
    //       user code with narrowing conversion fails.
    //     - Intra-workspace sibling header stays on user `-I`/`/I` so workspace headers
    //       are linted!
    {
        argo::process::NativeProcessRunner lint_runner;
        const auto lint_root = tmp->path() / "lints_isystem_e2e";
        const auto ext_dep_dir = lint_root / "ext_noisy";
        const auto app_dir = lint_root / "lint_app";

        ctx.expect(argo::fs::create_directories(ext_dep_dir / "include").has_value(),
                   "mkdir ext_noisy/include");
        ctx.expect(argo::fs::create_directories(app_dir / "src").has_value(), "mkdir lint_app/src");

        ctx.expect(argo::fs::write_text_file(
                       ext_dep_dir / "include" / "noisy.hpp",
                       "#pragma once\n"
                       "inline int noisy_value() {\n"
                       "    int x = 3.14;\n"
                       "    return x;\n"
                       "}\n")
                       .has_value(),
                   "write ext_noisy/include/noisy.hpp with implicit narrowing conversion");

        ctx.expect(argo::fs::write_text_file(
                       app_dir / "Argo.toml",
                       "[package]\n"
                       "name = \"lint_app\"\n"
                       "version = \"0.1.0\"\n"
                       "edition = \"23\"\n\n"
                       "[lints.cxx]\n"
                       "conversion = \"deny\"\n\n"
                       "[dependencies]\n"
                       "ext_noisy = { path = \"../ext_noisy\", "
                       "include_dirs = [\"include\"] }\n")
                       .has_value(),
                   "write lint_app Argo.toml");

        ctx.expect(argo::fs::write_text_file(
                       app_dir / "src" / "main.cpp",
                       "#include \"noisy.hpp\"\n"
                       "int main() { return noisy_value() == 3 ? 0 : 1; }\n")
                       .has_value(),
                   "write clean lint_app src/main.cpp");

        argo::build::BuildExecOptions lint_exec;
        lint_exec.lockfile_dir = app_dir;
        lint_exec.write_lockfile = false;

        const auto ok_build = argo::build::build_project(app_dir, BuildProfile::Debug, real_tc,
                                                         lint_runner, 2, lint_exec);
        ctx.expect(ok_build.has_value(),
                   ok_build ? "build with [lints.cxx] conversion=deny succeeds when "
                              "narrowing conversion is in external -isystem header"
                            : ("lints -isystem build failed: " + ok_build.error()));
        if (ok_build) {
            std::error_code canon_ec;
            const std::string ext_inc =
                std::filesystem::weakly_canonical(ext_dep_dir / "include", canon_ec).string();
            const auto has_in = [](const std::vector<std::string>& dirs, std::string_view needle) {
                return std::ranges::any_of(dirs, [needle](const std::string& d) {
                    std::error_code item_ec;
                    return std::filesystem::weakly_canonical(d, item_ec).string() == needle;
                });
            };
            ctx.expect(has_in(ok_build->effective_opts.system_include_dirs, ext_inc),
                       "external dep include dir placed in system_include_dirs (-isystem)");
            ctx.expect(!has_in(ok_build->effective_opts.include_dirs, ext_inc),
                       "external dep include dir excluded from user include_dirs (-I)");
        }

        // Now introduce an implicit narrowing conversion in user code -> MUST FAIL!
        ctx.expect(argo::fs::write_text_file(app_dir / "src" / "main.cpp",
                                             "#include \"noisy.hpp\"\n"
                                             "int main() {\n"
                                             "    int bad = 2.71;\n"
                                             "    return noisy_value() + bad;\n"
                                             "}\n")
                       .has_value(),
                   "write lint_app src/main.cpp with user narrowing conversion");

        const auto bad_build = argo::build::build_project(app_dir, BuildProfile::Debug, real_tc,
                                                          lint_runner, 2, lint_exec);
        ctx.expect(!bad_build.has_value(),
                   "build with [lints.cxx] conversion=deny FAILS on user narrowing "
                   "conversion");

        // Intra-workspace sibling header stays on `-I` and IS linted via
        // `[workspace.lints.cxx]` + `[lints] workspace = true`!
        const auto ws_lint_root = lint_root / "lint_ws";
        const auto ws_lib = ws_lint_root / "crates" / "ws_lib";
        const auto ws_app = ws_lint_root / "crates" / "ws_app";
        ctx.expect(argo::fs::create_directories(ws_lib / "include").has_value(),
                   "mkdir ws_lib/include");
        ctx.expect(argo::fs::create_directories(ws_lib / "src").has_value(), "mkdir ws_lib/src");
        ctx.expect(argo::fs::create_directories(ws_app / "src").has_value(), "mkdir ws_app/src");

        ctx.expect(argo::fs::write_text_file(
                       ws_lint_root / "Argo.toml",
                       "[workspace]\n"
                       "members = [\"crates/ws_lib\", \"crates/ws_app\"]\n\n"
                       "[workspace.lints.cxx]\n"
                       "conversion = \"deny\"\n")
                       .has_value(),
                   "write lint_ws Argo.toml");
        ctx.expect(argo::fs::write_text_file(ws_lib / "Argo.toml",
                                             "[package]\n"
                                             "name = \"ws_lib\"\n"
                                             "version = \"0.1.0\"\n"
                                             "edition = \"23\"\n")
                       .has_value(),
                   "write ws_lib Argo.toml");
        ctx.expect(argo::fs::write_text_file(ws_lib / "include" / "ws_hdr.hpp",
                                             "#pragma once\n"
                                             "inline int ws_narrow() {\n"
                                             "    int y = 3.14;\n"
                                             "    return y;\n"
                                             "}\n")
                       .has_value(),
                   "write ws_lib/include/ws_hdr.hpp with narrowing conversion");
        ctx.expect(argo::fs::write_text_file(ws_lib / "src" / "lib.cppm",
                                             "export module ws_lib;\nexport int ws_ok() { return 1; }\n")
                       .has_value(),
                   "write ws_lib/src/lib.cppm");
        ctx.expect(argo::fs::write_text_file(ws_app / "Argo.toml",
                                             "[package]\n"
                                             "name = \"ws_app\"\n"
                                             "version = \"0.1.0\"\n"
                                             "edition = \"23\"\n\n"
                                             "[lints]\n"
                                             "workspace = true\n\n"
                                             "[dependencies]\n"
                                             "ws_lib = { path = \"../ws_lib\" }\n")
                       .has_value(),
                   "write ws_app Argo.toml");
        ctx.expect(argo::fs::write_text_file(ws_app / "src" / "main.cpp",
                                             "#include \"ws_hdr.hpp\"\n"
                                             "int main() { return ws_narrow(); }\n")
                       .has_value(),
                   "write ws_app/src/main.cpp");

        argo::build::BuildExecOptions ws_lint_exec;
        ws_lint_exec.target_root_override = ws_lint_root / "target";
        ws_lint_exec.lockfile_dir = ws_lint_root;
        ws_lint_exec.write_lockfile = false;

        const auto ws_bad = argo::build::build_project(ws_app, BuildProfile::Debug, real_tc,
                                                       lint_runner, 2, ws_lint_exec);
        ctx.expect(!ws_bad.has_value(),
                   "intra-workspace sibling header stays on -I and fails "
                   "[workspace.lints.cxx] conversion=deny");
    }

    // 13. Feature Macro Cross-Package Isolation:
    //     `dep_feat = { path = "../dep_feat", features = ["simd"] }` defines
    //     `ARGO_FEATURE_SIMD` inside `dep_feat` ONLY, leaving it UNDEFINED in the
    //     downstream consumer!
    {
        argo::process::NativeProcessRunner feat_runner;
        const auto feat_root = tmp->path() / "feature_isolation_e2e";
        const auto dep_dir = feat_root / "dep_feat";
        const auto cons_dir = feat_root / "feat_consumer";

        ctx.expect(argo::fs::create_directories(dep_dir / "src").has_value(), "mkdir dep_feat/src");
        ctx.expect(argo::fs::create_directories(cons_dir / "src").has_value(),
                   "mkdir feat_consumer/src");

        ctx.expect(argo::fs::write_text_file(dep_dir / "Argo.toml",
                                             "[package]\n"
                                             "name = \"dep_feat\"\n"
                                             "version = \"0.1.0\"\n"
                                             "edition = \"23\"\n\n"
                                             "[features]\n"
                                             "simd = []\n")
                       .has_value(),
                   "write dep_feat Argo.toml");
        ctx.expect(argo::fs::write_text_file(dep_dir / "src" / "lib.cppm",
                                             "export module dep_feat;\n\n"
                                             "export int dep_has_simd() {\n"
                                             "#ifdef ARGO_FEATURE_SIMD\n"
                                             "    return 1;\n"
                                             "#else\n"
                                             "    return 0;\n"
                                             "#endif\n"
                                             "}\n")
                       .has_value(),
                   "write dep_feat src/lib.cppm");

        ctx.expect(argo::fs::write_text_file(
                       cons_dir / "Argo.toml",
                       "[package]\n"
                       "name = \"feat_consumer\"\n"
                       "version = \"0.1.0\"\n"
                       "edition = \"23\"\n\n"
                       "[dependencies]\n"
                       "dep_feat = { path = \"../dep_feat\", features = [\"simd\"] }\n")
                       .has_value(),
                   "write feat_consumer Argo.toml");
        ctx.expect(argo::fs::write_text_file(cons_dir / "src" / "main.cpp",
                                             "import dep_feat;\n\n"
                                             "int main() {\n"
                                             "#ifdef ARGO_FEATURE_SIMD\n"
                                             "    return 99;\n"
                                             "#else\n"
                                             "    return dep_has_simd() == 1 ? 0 : 2;\n"
                                             "#endif\n"
                                             "}\n")
                       .has_value(),
                   "write feat_consumer src/main.cpp");

        argo::build::BuildExecOptions feat_exec;
        feat_exec.lockfile_dir = cons_dir;
        feat_exec.write_lockfile = false;

        const auto feat_built = argo::build::build_project(cons_dir, BuildProfile::Debug, real_tc,
                                                           feat_runner, 2, feat_exec);
        ctx.expect(feat_built.has_value(),
                   feat_built ? "feature-isolated build succeeded"
                              : ("feature-isolated build failed: " + feat_built.error()));
        if (feat_built) {
            const bool leaked = std::ranges::any_of(
                feat_built->effective_opts.defines,
                [](const std::string& d) { return d.starts_with("ARGO_FEATURE_SIMD"); });
            ctx.expect(!leaked, "ARGO_FEATURE_SIMD does not leak into consumer effective_opts");
        }

        const std::vector<std::string> no_args;
        const auto feat_rc = argo::build::run_project(cons_dir, BuildProfile::Debug, no_args,
                                                      real_tc, feat_runner, 2, "", feat_exec);
        ctx.expect(feat_rc.has_value() && *feat_rc == 0,
                   "dep sees ARGO_FEATURE_SIMD while consumer leaves it undefined");
    }

    // 14. BMI-Only `check_project`:
    //     `check_project` on a package with a library dependency compiles ONLY the
    //     dependency's BMI, emitting ZERO dependency `obj/` objects and archives,
    //     while a subsequent `build_project` still succeeds cleanly!
    {
        argo::process::NativeProcessRunner chk_runner;
        const auto chk_root = tmp->path() / "bmi_only_check_e2e";
        const auto dep_dir = chk_root / "chk_dep";
        const auto app_dir = chk_root / "chk_app";

        ctx.expect(argo::fs::create_directories(dep_dir / "src").has_value(), "mkdir chk_dep/src");
        ctx.expect(argo::fs::create_directories(app_dir / "src").has_value(), "mkdir chk_app/src");

        ctx.expect(argo::fs::write_text_file(dep_dir / "Argo.toml",
                                             "[package]\n"
                                             "name = \"chk_dep\"\n"
                                             "version = \"0.1.0\"\n"
                                             "edition = \"23\"\n")
                       .has_value(),
                   "write chk_dep Argo.toml");
        ctx.expect(argo::fs::write_text_file(dep_dir / "src" / "lib.cppm",
                                             "export module chk_dep;\n"
                                             "export int dep_val() { return 42; }\n")
                       .has_value(),
                   "write chk_dep src/lib.cppm");
        ctx.expect(argo::fs::write_text_file(dep_dir / "src" / "extra.cpp",
                                             "int dep_extra_helper() { return 7; }\n")
                       .has_value(),
                   "write chk_dep src/extra.cpp");
        ctx.expect(argo::fs::write_text_file(dep_dir / "src" / "c_helper.c",
                                             "int dep_c_helper(void) { return 3; }\n")
                       .has_value(),
                   "write chk_dep src/c_helper.c");

        ctx.expect(argo::fs::write_text_file(app_dir / "Argo.toml",
                                             "[package]\n"
                                             "name = \"chk_app\"\n"
                                             "version = \"0.1.0\"\n"
                                             "edition = \"23\"\n\n"
                                             "[dependencies]\n"
                                             "chk_dep = { path = \"../chk_dep\" }\n")
                       .has_value(),
                   "write chk_app Argo.toml");
        ctx.expect(argo::fs::write_text_file(app_dir / "src" / "main.cpp",
                                             "import chk_dep;\n"
                                             "int main() { return dep_val() == 42 ? 0 : 1; }\n")
                       .has_value(),
                   "write chk_app src/main.cpp");

        const auto chk_res =
            argo::build::check_project(app_dir, BuildProfile::Debug, real_tc, chk_runner, 2);
        ctx.expect(chk_res.has_value(),
                   chk_res ? "BMI-only check_project succeeded"
                           : ("BMI-only check_project failed: " + chk_res.error()));

        const auto deps_dir = app_dir / "target" / "debug" / "deps";
        const auto dep_out_dir = deps_dir / "chk_dep";
        const auto dep_pcm = dep_out_dir / "pcm" / ("chk_dep" + bmi_ext);
        ctx.expect(argo::fs::exists(dep_pcm).value_or(false),
                   "check_project produced dependency BMI chk_dep" + bmi_ext);

        std::size_t dep_obj_count = 0;
        std::size_t dep_archive_count = 0;
        std::error_code walk_ec;
        if (std::filesystem::is_directory(deps_dir, walk_ec) && !walk_ec) {
            for (std::filesystem::recursive_directory_iterator it(deps_dir, walk_ec), end;
                 it != end && !walk_ec; it.increment(walk_ec)) {
                std::error_code item_ec;
                if (!it->is_regular_file(item_ec) || item_ec) {
                    continue;
                }
                const auto p = it->path();
                const auto ext = p.extension();
                const bool is_msvc_ifc_sidecar = (real_tc.toolchain_id() == "msvc" &&
                                                  p.filename().string().ends_with(".ifc.obj"));
                if ((ext == ".o" || ext == ".obj") && !is_msvc_ifc_sidecar) {
                    ++dep_obj_count;
                } else if (ext == ".a" || ext == ".lib") {
                    ++dep_archive_count;
                }
            }
        }
        ctx.expect_eq(dep_obj_count, std::size_t{0},
                      "BMI-only check_project emitted ZERO dependency object files");
        ctx.expect_eq(dep_archive_count, std::size_t{0},
                      "BMI-only check_project emitted ZERO dependency archives");

        // Subsequent full build_project must still compile dep obj + archive and link!
        const auto full_built =
            argo::build::build_project(app_dir, BuildProfile::Debug, real_tc, chk_runner, 2);
        ctx.expect(full_built.has_value() && full_built->executable.has_value(),
                   full_built ? "build_project succeeds after BMI-only check_project"
                              : ("build_project after check failed: " + full_built.error()));
        ctx.expect(
            argo::fs::exists(deps_dir / real_tc.static_lib_filename("chk_dep")).value_or(false),
            "subsequent build_project creates chk_dep archive");
    }

    return ctx.summary();
}
