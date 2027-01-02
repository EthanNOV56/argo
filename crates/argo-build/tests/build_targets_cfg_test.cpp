import std;
import argo.test;
import argo.test.support;
import argo.build.ops;
import argo.compdb;
import argo.fs;
import argo.process;
import argo.process.native;
import argo.toolchain;
import argo.toolchain.test_support;

using argo::test::discover_test_toolchain;
using argo::test::try_create_symlink;

int main() {
    argo::test::Context ctx;
    using argo::toolchain::BuildProfile;

    auto tmp = argo::test::TempDir::create("build_targets_cfg_test");
    ctx.expect(tmp.has_value(), "TempDir created for build_targets_cfg_test");
    if (!tmp) {
        return ctx.summary();
    }

    argo::process::NativeProcessRunner real_runner;
    auto ed_tc_exp = discover_test_toolchain(real_runner, /*use_global_std_cache=*/false);
    ctx.expect(ed_tc_exp.has_value(),
               ed_tc_exp ? "discover local toolchain for targets & cfg E2E test"
                         : ("discover local toolchain failed: " + ed_tc_exp.error()));
    if (!ed_tc_exp) {
        return ctx.summary();
    }

    const argo::toolchain::Toolchain& ed_tc = **ed_tc_exp;
    const bool ed_msvc = ed_tc.uses_msvc_flags();
    const bool is_win_runtime = (ed_tc.runtime_lib_env_var() == "PATH");
    argo::process::NativeProcessRunner ed_runner;
    const std::vector<std::string> empty_args;

    // 17a. Bug #1: Symlink-safe `[build].sources` glob matching & symlink dedup
    {
        const auto ext_root = tmp->path() / "sym_ext_src" / "Forest";
        const auto sym_proj = tmp->path() / "sym_proj";
        ctx.expect(argo::fs::create_directories(ext_root).has_value(), "mkdir sym_ext_src/Forest");
        ctx.expect(argo::fs::create_directories(sym_proj / "src" / "Forest").has_value(),
                   "mkdir sym_proj/src/Forest");
        ctx.expect(argo::fs::write_text_file(ext_root / "tree.cpp",
                                             "int tree_val() { return 20; }\n")
                       .has_value(),
                   "write ext tree.cpp");
        ctx.expect(argo::fs::write_text_file(ext_root / "leaf.cpp",
                                             "int leaf_val() { return 22; }\n")
                       .has_value(),
                   "write ext leaf.cpp");

        const auto sym1 = try_create_symlink(
            std::filesystem::path("../../../sym_ext_src/Forest/tree.cpp"),
            sym_proj / "src" / "Forest" / "tree.cpp");
        if (sym1.skipped()) {
            std::println("[SKIP] symlink test skipped on Windows (privilege required): {}",
                         sym1.detail);
        } else {
            ctx.expect(sym1.created(), "create symlink src/Forest/tree.cpp");
            const auto sym2 = try_create_symlink(
                std::filesystem::path("../../../sym_ext_src/Forest/tree.cpp"),
                sym_proj / "src" / "Forest" / "tree_alias.cpp");
            ctx.expect(sym2.created(), "create duplicate symlink src/Forest/tree_alias.cpp");
            const auto sym3 = try_create_symlink(
                std::filesystem::path("../../../sym_ext_src/Forest/leaf.cpp"),
                sym_proj / "src" / "Forest" / "leaf.cpp");
            ctx.expect(sym3.created(), "create symlink src/Forest/leaf.cpp");

            ctx.expect(argo::fs::write_text_file(
                           sym_proj / "src" / "main.cpp",
                           "int tree_val();\nint leaf_val();\n"
                           "int main() { return (tree_val() + leaf_val() == 42) ? 0 : 1; }\n")
                           .has_value(),
                       "write sym_proj src/main.cpp");
            ctx.expect(argo::fs::write_text_file(
                           sym_proj / "Argo.toml",
                           "[package]\n"
                           "name = \"sym_proj\"\n"
                           "version = \"0.1.0\"\n"
                           "edition = \"17\"\n\n"
                           "[build]\n"
                           "sources = [\"src/Forest/*.cpp\", \"src/main.cpp\"]\n")
                           .has_value(),
                       "write sym_proj Argo.toml");

            const auto sym_rc = argo::build::run_project(sym_proj, BuildProfile::Debug, empty_args,
                                                         ed_tc, ed_runner, 2);
            ctx.expect(sym_rc.has_value() && *sym_rc == 0,
                       sym_rc ? "symlink glob + symlink dedup built & ran cleanly"
                              : ("symlink glob build failed: " + sym_rc.error()));
        }
    }

    // 17b. Bug #1: `[build].exclude` skips uncompilable file (auto-discovery & explicit)
    {
        const auto ex_proj = tmp->path() / "exclude_proj";
        ctx.expect(argo::fs::create_directories(ex_proj / "src").has_value(),
                   "mkdir exclude_proj/src");
        ctx.expect(argo::fs::write_text_file(ex_proj / "src" / "win_only.c",
                                             "#error \"win_only.c must be excluded\"\n")
                       .has_value(),
                   "write uncompilable src/win_only.c");
        ctx.expect(argo::fs::write_text_file(ex_proj / "src" / "main.cpp",
                                             "int main() { return 0; }\n")
                       .has_value(),
                   "write exclude_proj src/main.cpp");
        ctx.expect(argo::fs::write_text_file(ex_proj / "Argo.toml",
                                             "[package]\n"
                                             "name = \"exclude_proj\"\n"
                                             "version = \"0.1.0\"\n"
                                             "edition = \"17\"\n\n"
                                             "[build]\n"
                                             "exclude = [\"src/win_only.c\"]\n")
                       .has_value(),
                   "write exclude_proj Argo.toml (auto-discovery)");

        const auto ex_rc1 = argo::build::run_project(ex_proj, BuildProfile::Debug, empty_args,
                                                     ed_tc, ed_runner, 2);
        ctx.expect(ex_rc1.has_value() && *ex_rc1 == 0,
                   ex_rc1 ? "[build].exclude skips uncompilable file in auto-discovery"
                          : ("exclude auto-discovery failed: " + ex_rc1.error()));

        // Also test `[build].exclude` combined with explicit `[build].sources` glob
        ctx.expect(argo::fs::write_text_file(ex_proj / "Argo.toml",
                                             "[package]\n"
                                             "name = \"exclude_proj\"\n"
                                             "version = \"0.1.0\"\n"
                                             "edition = \"17\"\n\n"
                                             "[build]\n"
                                             "sources = [\"src/*\"]\n"
                                             "exclude = [\"src/win_only.c\"]\n")
                       .has_value(),
                   "write exclude_proj Argo.toml (explicit sources)");
        const auto ex_rc2 = argo::build::run_project(ex_proj, BuildProfile::Debug, empty_args,
                                                     ed_tc, ed_runner, 2);
        ctx.expect(ex_rc2.has_value() && *ex_rc2 == 0,
                   ex_rc2 ? "[build].exclude skips uncompilable file in explicit sources"
                          : ("exclude explicit sources failed: " + ex_rc2.error()));
    }

    // 17c. Bug #2: `[[bin]]` path omitted from `[build].sources` builds & runs cleanly
    {
        const auto bin_proj = tmp->path() / "bin_omitted_proj";
        ctx.expect(argo::fs::create_directories(bin_proj / "src").has_value(),
                   "mkdir bin_omitted_proj/src");
        ctx.expect(argo::fs::write_text_file(bin_proj / "src" / "core.cpp",
                                             "int core_answer() { return 42; }\n")
                       .has_value(),
                   "write bin_omitted_proj src/core.cpp");
        ctx.expect(argo::fs::write_text_file(
                       bin_proj / "src" / "cli_main.cpp",
                       "int core_answer();\n"
                       "int main() { return core_answer() == 42 ? 0 : 1; }\n")
                       .has_value(),
                   "write bin_omitted_proj src/cli_main.cpp");
        ctx.expect(argo::fs::write_text_file(bin_proj / "Argo.toml",
                                             "[package]\n"
                                             "name = \"bin_omitted_proj\"\n"
                                             "version = \"0.1.0\"\n"
                                             "edition = \"17\"\n\n"
                                             "[build]\n"
                                             "sources = [\"src/core.cpp\"]\n\n"
                                             "[[bin]]\n"
                                             "name = \"mycli\"\n"
                                             "path = \"src/cli_main.cpp\"\n")
                       .has_value(),
                   "write bin_omitted_proj Argo.toml");

        const auto bin_rc = argo::build::run_project(bin_proj, BuildProfile::Debug, empty_args,
                                                     ed_tc, ed_runner, 2, "mycli");
        ctx.expect(bin_rc.has_value() && *bin_rc == 0,
                   bin_rc ? "[[bin]] omitted from [build].sources builds & runs cleanly"
                          : ("[[bin]] omitted build failed: " + bin_rc.error()));
    }

    // 17d. `[build].system_include_dirs` emits canonical `-isystem` in compdb &
    //      suppresses warnings in vendored `third_party/` headers under `-Werror`
    {
        const auto sys_proj = tmp->path() / "sysinc_proj";
        ctx.expect(argo::fs::create_directories(sys_proj / "src").has_value(),
                   "mkdir sysinc_proj/src");
        ctx.expect(argo::fs::create_directories(sys_proj / "third_party").has_value(),
                   "mkdir sysinc_proj/third_party");
        ctx.expect(argo::fs::write_text_file(
                       sys_proj / "third_party" / "noisy.hpp",
                       "#pragma once\n"
                       "inline int noisy_fn(int unused_param) { return 42; }\n")
                       .has_value(),
                   "write third_party/noisy.hpp with unused parameter");
        ctx.expect(argo::fs::write_text_file(
                       sys_proj / "src" / "main.cpp",
                       "#include \"noisy.hpp\"\n"
                       "int main() { return noisy_fn(7) == 42 ? 0 : 1; }\n")
                       .has_value(),
                   "write sysinc_proj src/main.cpp");
        const std::string sys_warn_flags =
            ed_msvc ? "[\"/W4\", \"/WX\"]" : "[\"-Wall\", \"-Wextra\", \"-Werror\"]";
        ctx.expect(argo::fs::write_text_file(sys_proj / "Argo.toml",
                                             std::format("[package]\n"
                                                         "name = \"sysinc_proj\"\n"
                                                         "version = \"0.1.0\"\n"
                                                         "edition = \"17\"\n\n"
                                                         "[build]\n"
                                                         "system_include_dirs = [\"third_party\"]\n"
                                                         "flags = {}\n",
                                                         sys_warn_flags))
                       .has_value(),
                   "write sysinc_proj Argo.toml");

        const auto sys_rc = argo::build::run_project(sys_proj, BuildProfile::Debug, empty_args,
                                                     ed_tc, ed_runner, 2);
        ctx.expect(sys_rc.has_value() && *sys_rc == 0,
                   sys_rc ? "[build].system_include_dirs suppresses third_party "
                            "warnings under warnings-as-errors"
                          : ("system_include_dirs build failed: " + sys_rc.error()));

        const auto sys_db =
            argo::fs::read_text_file(sys_proj / "target" / "debug" / "compile_commands.json");
        std::error_code c_ec;
        const auto canon_tp = std::filesystem::weakly_canonical(sys_proj / "third_party", c_ec);
        const std::string expected_sys_flag = ed_msvc ? "\"/external:I\"" : "\"-isystem\"";
        ctx.expect(sys_db.has_value() && sys_db->contains(expected_sys_flag) &&
                       sys_db->contains(argo::compdb::json_quote(canon_tp.string())),
                   "compile_commands.json emits canonical system include dir");
    }

    // 17e. Per-target `[lib]` & `[[bin]]` isolation + Bug #4 no-op staticlib/cdylib
    {
        const auto iso_proj = tmp->path() / "lib_bin_iso_proj";
        ctx.expect(argo::fs::create_directories(iso_proj / "src").has_value(),
                   "mkdir lib_bin_iso_proj/src");
        ctx.expect(argo::fs::create_directories(iso_proj / "bin_extra").has_value(),
                   "mkdir lib_bin_iso_proj/bin_extra");
        ctx.expect(argo::fs::write_text_file(iso_proj / "src" / "shared.cpp",
                                             "int shared_base() { return 20; }\n")
                       .has_value(),
                   "write src/shared.cpp");
        ctx.expect(argo::fs::write_text_file(
                       iso_proj / "src" / "c_api.cpp",
                       "#ifndef LIB_ONLY_MACRO\n"
                       "#error \"LIB_ONLY_MACRO missing in [lib].sources\"\n"
                       "#endif\n"
                       "#ifdef BIN_ONLY_MACRO\n"
                       "#error \"BIN_ONLY_MACRO leaked into [lib].sources\"\n"
                       "#endif\n"
                       "#ifdef _WIN32\n"
                       "#define ISO_C_API __declspec(dllexport)\n"
                       "#else\n"
                       "#define ISO_C_API\n"
                       "#endif\n"
                       "extern \"C\" ISO_C_API int c_api_val() { return 99; }\n")
                       .has_value(),
                   "write src/c_api.cpp");
        ctx.expect(argo::fs::write_text_file(
                       iso_proj / "bin_extra" / "helper.cpp",
                       "#ifndef BIN_ONLY_MACRO\n"
                       "#error \"BIN_ONLY_MACRO missing in [[bin]].sources\"\n"
                       "#endif\n"
                       "#ifdef LIB_ONLY_MACRO\n"
                       "#error \"LIB_ONLY_MACRO leaked into [[bin]].sources\"\n"
                       "#endif\n"
                       "int bin_helper() { return 22; }\n")
                       .has_value(),
                   "write bin_extra/helper.cpp");
        ctx.expect(argo::fs::write_text_file(
                       iso_proj / "src" / "bin_main.cpp",
                       "#ifdef LIB_ONLY_MACRO\n"
                       "#error \"LIB_ONLY_MACRO leaked into [[bin]]\"\n"
                       "#endif\n"
                       "#ifndef BIN_ONLY_MACRO\n"
                       "#error \"BIN_ONLY_MACRO missing in [[bin]]\"\n"
                       "#endif\n"
                       "int shared_base();\nint bin_helper();\n"
                       "int main() { return (shared_base() + bin_helper() == 42) ? 0 "
                       ": 1; }\n")
                       .has_value(),
                   "write src/bin_main.cpp");
        const std::string iso_lib_flags = ed_msvc ? "[\"/W4\"]" : "[\"-fvisibility=hidden\"]";
        const std::string iso_lib_link_flags = is_win_runtime ? "[]" : "[\"-Wl,-Bsymbolic\"]";
        ctx.expect(argo::fs::write_text_file(
                       iso_proj / "Argo.toml",
                       std::format("[package]\n"
                                   "name = \"lib_bin_iso_proj\"\n"
                                   "version = \"0.1.0\"\n"
                                   "edition = \"17\"\n\n"
                                   "[build]\n"
                                   "sources = [\"src/shared.cpp\"]\n\n"
                                   "[lib]\n"
                                   "crate-type = [\"staticlib\", \"cdylib\"]\n"
                                   "sources = [\"src/c_api.cpp\"]\n"
                                   "defines = [\"LIB_ONLY_MACRO=1\"]\n"
                                   "flags = {}\n"
                                   "link_flags = {}\n\n"
                                   "[[bin]]\n"
                                   "name = \"iso_cli\"\n"
                                   "path = \"src/bin_main.cpp\"\n"
                                   "sources = [\"bin_extra/*.cpp\"]\n"
                                   "defines = [\"BIN_ONLY_MACRO=1\"]\n",
                                   iso_lib_flags, iso_lib_link_flags))
                       .has_value(),
                   "write lib_bin_iso_proj Argo.toml");

        const auto iso_b1 =
            argo::build::build_project(iso_proj, BuildProfile::Debug, ed_tc, ed_runner, 2);
        ctx.expect(iso_b1.has_value(),
                   iso_b1 ? "per-target [lib]+[[bin]] cold build succeeded"
                          : ("per-target [lib]+[[bin]] build failed: " + iso_b1.error()));
        if (iso_b1) {
            ctx.expect(iso_b1->staticlib_path.has_value() && iso_b1->staticlib_rebuilt,
                       "cold build sets staticlib_rebuilt == true");
            ctx.expect(iso_b1->cdylib_path.has_value() && iso_b1->cdylib_rebuilt,
                       "cold build sets cdylib_rebuilt == true");
            if (!ed_tc.import_lib_filename("lib_bin_iso_proj").empty()) {
                ctx.expect(iso_b1->cdylib_import_lib_path.has_value() &&
                               argo::fs::exists(*iso_b1->cdylib_import_lib_path).value_or(false),
                           "Windows cdylib emits tracked import .lib");
            }
            ctx.expect(iso_b1->binaries.contains("iso_cli"), "built iso_cli binary target");
        }

        // Second build (no-op): staticlib_rebuilt & cdylib_rebuilt MUST both be false!
        const auto iso_b2 =
            argo::build::build_project(iso_proj, BuildProfile::Debug, ed_tc, ed_runner, 2);
        ctx.expect(iso_b2.has_value(), "per-target [lib]+[[bin]] no-op build ok");
        if (iso_b2) {
            ctx.expect(!iso_b2->staticlib_rebuilt,
                       "no-op rebuild skips archive (staticlib_rebuilt == false)");
            ctx.expect(!iso_b2->cdylib_rebuilt,
                       "no-op rebuild skips cdylib link (cdylib_rebuilt == false)");
        }

        const auto iso_rc = argo::build::run_project(iso_proj, BuildProfile::Debug, empty_args,
                                                     ed_tc, ed_runner, 2, "iso_cli");
        ctx.expect(iso_rc.has_value() && *iso_rc == 0, "iso_cli runs cleanly with exit 0");
    }

    // 17f. Advisory `TargetDirLock` reentrancy (same-thread nested acquire)
    {
        const auto lock_dir = tmp->path() / "target_lock_test";
        auto lock1 = argo::fs::acquire_target_lock(lock_dir);
        ctx.expect(lock1.has_value() && lock1->is_locked(), "first acquire_target_lock succeeds");
        auto lock2 = argo::fs::acquire_target_lock(lock_dir);
        ctx.expect(lock2.has_value() && lock2->is_locked(),
                   "nested same-thread acquire_target_lock is reentrant (no deadlock)");
        if (lock2) {
            argo::fs::TargetDirLock lock3 = std::move(*lock2);
            ctx.expect(lock3.is_locked() && !lock2->is_locked(),
                       "TargetDirLock move transfers ownership cleanly");
        }
        ctx.expect(argo::fs::exists(lock_dir / ".argo-lock").value_or(false),
                   "acquire_target_lock creates .argo-lock file");
    }

    // 17g. Consumer-overrides-dep define precedence, `private_defines` isolation,
    //      link_flags deduplication, and `.cc` example auto-discovery
    {
        const auto def_root = tmp->path() / "def_prec_ws";
        const auto dep_dir = def_root / "dep_pkg";
        const auto app_dir = def_root / "app_pkg";
        ctx.expect(argo::fs::create_directories(dep_dir / "include").has_value(),
                   "mkdir dep_pkg/include");
        ctx.expect(argo::fs::create_directories(dep_dir / "src").has_value(), "mkdir dep_pkg/src");
        ctx.expect(argo::fs::create_directories(app_dir / "src").has_value(), "mkdir app_pkg/src");
        ctx.expect(argo::fs::create_directories(app_dir / "examples").has_value(),
                   "mkdir app_pkg/examples");

        const std::string dedup_link_flag =
            is_win_runtime ? (ed_msvc ? "/INCREMENTAL:NO" : "-Wl,/INCREMENTAL:NO") : "-pthread";
        const std::string def_warn_flags =
            ed_msvc ? "[\"/W4\", \"/WX\"]" : "[\"-Wall\", \"-Wextra\", \"-Werror\"]";

        ctx.expect(argo::fs::write_text_file(
                       dep_dir / "Argo.toml",
                       std::format("[package]\n"
                                   "name = \"dep_pkg\"\n"
                                   "version = \"0.1.0\"\n"
                                   "edition = \"17\"\n\n"
                                   "[build]\n"
                                   "defines = [\"SHARED_MODE=0\"]\n"
                                   "public_defines = [\"PUB_VAL=10\"]\n"
                                   "private_defines = [\"DEP_PRIV=99\"]\n"
                                   "link_flags = [\"{}\"]\n",
                                   dedup_link_flag))
                       .has_value(),
                   "write dep_pkg Argo.toml");
        ctx.expect(argo::fs::write_text_file(dep_dir / "include" / "dep_pkg.hpp",
                                             "#pragma once\nint dep_priv_val();\n")
                       .has_value(),
                   "write dep_pkg.hpp");
        ctx.expect(argo::fs::write_text_file(
                       dep_dir / "src" / "dep.cpp",
                       "#include \"dep_pkg.hpp\"\n"
                       "static_assert(SHARED_MODE == 0, \"dep sees own SHARED_MODE=0\");\n"
                       "static_assert(PUB_VAL == 10, \"dep sees PUB_VAL=10\");\n"
                       "static_assert(DEP_PRIV == 99, \"dep sees DEP_PRIV=99\");\n"
                       "int dep_priv_val() { return DEP_PRIV; }\n")
                       .has_value(),
                   "write dep_pkg/src/dep.cpp");

        ctx.expect(argo::fs::write_text_file(
                       app_dir / "Argo.toml",
                       std::format("[package]\n"
                                   "name = \"app_pkg\"\n"
                                   "version = \"0.1.0\"\n"
                                   "edition = \"17\"\n\n"
                                   "[build]\n"
                                   "defines = [\"SHARED_MODE=1\"]\n"
                                   "flags = {}\n"
                                   "link_flags = [\"{}\"]\n\n"
                                   "[dependencies]\n"
                                   "dep_pkg = {{ path = \"../dep_pkg\" }}\n",
                                   def_warn_flags, dedup_link_flag))
                       .has_value(),
                   "write app_pkg Argo.toml");
        ctx.expect(argo::fs::write_text_file(
                       app_dir / "src" / "main.cpp",
                       "#include \"dep_pkg.hpp\"\n"
                       "static_assert(SHARED_MODE == 1, \"consumer overrides dep define\");\n"
                       "static_assert(PUB_VAL == 10, \"public_defines propagated\");\n"
                       "#ifdef DEP_PRIV\n"
                       "#error \"private_defines leaked from dependency!\"\n"
                       "#endif\n"
                       "int main() { return dep_priv_val() == 99 ? 0 : 1; }\n")
                       .has_value(),
                   "write app_pkg/src/main.cpp");
        ctx.expect(argo::fs::write_text_file(
                       app_dir / "examples" / "demo_cc.cc",
                       "#include \"dep_pkg.hpp\"\n"
                       "int main() { return dep_priv_val() == 99 ? 0 : 1; }\n")
                       .has_value(),
                   "write app_pkg/examples/demo_cc.cc");

        argo::build::BuildExecOptions def_exec;
        def_exec.build_examples = true;
        const auto def_built =
            argo::build::build_project(app_dir, BuildProfile::Debug, ed_tc, ed_runner, 2, def_exec);
        ctx.expect(def_built.has_value(),
                   def_built ? "define precedence + private_defines + .cc example ok"
                             : ("def_prec build failed: " + def_built.error()));
        if (def_built) {
            ctx.expect(def_built->examples.contains("demo_cc"),
                       "examples/demo_cc.cc auto-discovered and built");
            const auto lf_count =
                std::ranges::count(def_built->effective_opts.link_flags, dedup_link_flag);
            ctx.expect_eq(lf_count, std::ptrdiff_t{1},
                          "standalone link_flag deduplicated across deps");
        }
        const auto app_rc = argo::build::run_project(app_dir, BuildProfile::Debug, empty_args,
                                                     ed_tc, ed_runner, 2);
        ctx.expect(app_rc.has_value() && *app_rc == 0, "app_pkg executes cleanly with exit 0");
        const auto ex_cc_rc = argo::build::run_example(app_dir, BuildProfile::Debug, "demo_cc",
                                                       empty_args, ed_tc, ed_runner, 2);
        ctx.expect(ex_cc_rc.has_value() && *ex_cc_rc == 0,
                   "examples/demo_cc.cc executes cleanly with exit 0");
    }

    // 17h. Target-specific `[target.'cfg(...)'.build]` & `[target.'cfg(...)'.dependencies]`
    //      live evaluation on the active host platform + toolchain!
    {
        const auto cfg_root = tmp->path() / "target_cfg_e2e";
        const auto win_dep = cfg_root / "win_only_dep";
        const auto unix_dep = cfg_root / "unix_only_dep";
        const auto cfg_app = cfg_root / "cfg_app";
        ctx.expect(argo::fs::create_directories(win_dep / "include").has_value(),
                   "mkdir win_only_dep/include");
        ctx.expect(argo::fs::create_directories(win_dep / "src").has_value(),
                   "mkdir win_only_dep/src");
        ctx.expect(argo::fs::create_directories(unix_dep / "include").has_value(),
                   "mkdir unix_only_dep/include");
        ctx.expect(argo::fs::create_directories(unix_dep / "src").has_value(),
                   "mkdir unix_only_dep/src");
        ctx.expect(argo::fs::create_directories(cfg_app / "src").has_value(), "mkdir cfg_app/src");

        ctx.expect(argo::fs::write_text_file(
                       win_dep / "Argo.toml",
                       "[package]\nname = \"win_only_dep\"\nversion = \"0.1.0\"\n"
                       "edition = \"17\"\n")
                       .has_value(),
                   "write win_only_dep Argo.toml");
        ctx.expect(argo::fs::write_text_file(win_dep / "include" / "plat_dep.hpp",
                                             "#pragma once\nint plat_dep_val();\n")
                       .has_value(),
                   "write win plat_dep.hpp");
        ctx.expect(argo::fs::write_text_file(
                       win_dep / "src" / "win.cpp",
                       "#include \"plat_dep.hpp\"\nint plat_dep_val() { return 42; }\n")
                       .has_value(),
                   "write win.cpp");

        ctx.expect(argo::fs::write_text_file(
                       unix_dep / "Argo.toml",
                       "[package]\nname = \"unix_only_dep\"\nversion = \"0.1.0\"\n"
                       "edition = \"17\"\n")
                       .has_value(),
                   "write unix_only_dep Argo.toml");
        ctx.expect(argo::fs::write_text_file(unix_dep / "include" / "plat_dep.hpp",
                                             "#pragma once\nint plat_dep_val();\n")
                       .has_value(),
                   "write unix plat_dep.hpp");
        ctx.expect(argo::fs::write_text_file(
                       unix_dep / "src" / "unix.cpp",
                       "#include \"plat_dep.hpp\"\nint plat_dep_val() { return 42; }\n")
                       .has_value(),
                   "write unix.cpp");

        ctx.expect(argo::fs::write_text_file(
                       cfg_app / "Argo.toml",
                       "[package]\n"
                       "name = \"cfg_app\"\n"
                       "version = \"0.1.0\"\n"
                       "edition = \"17\"\n\n"
                       "[target.'cfg(windows)'.build]\n"
                       "defines = [\"ARGO_CFG_PLAT=1\"]\n\n"
                       "[target.'cfg(windows)'.dependencies]\n"
                       "win_only_dep = { path = \"../win_only_dep\" }\n\n"
                       "[target.'cfg(unix)'.build]\n"
                       "defines = [\"ARGO_CFG_PLAT=2\"]\n\n"
                       "[target.'cfg(unix)'.dependencies]\n"
                       "unix_only_dep = { path = \"../unix_only_dep\" }\n")
                       .has_value(),
                   "write cfg_app Argo.toml");
        ctx.expect(argo::fs::write_text_file(
                       cfg_app / "src" / "main.cpp",
                       "#include \"plat_dep.hpp\"\n"
                       "#ifdef _WIN32\n"
                       "static_assert(ARGO_CFG_PLAT == 1, \"windows cfg active\");\n"
                       "#else\n"
                       "static_assert(ARGO_CFG_PLAT == 2, \"unix cfg active\");\n"
                       "#endif\n"
                       "int main() { return plat_dep_val() == 42 ? 0 : 1; }\n")
                       .has_value(),
                   "write cfg_app src/main.cpp");

        const auto cfg_rc = argo::build::run_project(cfg_app, BuildProfile::Debug, empty_args,
                                                     ed_tc, ed_runner, 2);
        ctx.expect(cfg_rc.has_value() && *cfg_rc == 0,
                   cfg_rc ? "[target.'cfg(...)'] build & dependencies resolved live"
                          : ("target cfg build failed: " + cfg_rc.error()));
    }

    return ctx.summary();
}
