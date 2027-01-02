import std;
import argo.test;
import argo.test.support;
import argo.build.irim;
import argo.build.ops;
import argo.build.test;
import argo.build.workspace;
import argo.fs;
import argo.manifest;
import argo.process;
import argo.process.native;
import argo.toolchain;
import argo.toolchain.clang_cl;
import argo.toolchain.test_support;

using argo::test::discover_test_toolchain;
using argo::test::RecordingNativeRunner;

namespace {

[[nodiscard]] std::string to_ascii_lower_local(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (const char c : sv) {
        out.push_back((c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c);
    }
    return out;
}

} // namespace

int main() {
    argo::test::Context ctx;
    using argo::toolchain::BuildProfile;

    auto tmp = argo::test::TempDir::create("irim_e2e_test");
    ctx.expect(tmp.has_value(), "TempDir created for irim_e2e_test");
    if (!tmp) {
        return ctx.summary();
    }

    argo::process::NativeProcessRunner real_runner;
    auto tc_exp = discover_test_toolchain(real_runner);
    ctx.expect(tc_exp.has_value(),
               tc_exp ? "discover local toolchain for irim E2E test"
                      : ("discover local toolchain failed: " + tc_exp.error()));
    if (!tc_exp) {
        return ctx.summary();
    }
    const argo::toolchain::Toolchain& real_tc = **tc_exp;
    const bool msvc_flags = real_tc.uses_msvc_flags();

    // Issue #3: `argo irim` incremental repeat runs compile ZERO unchanged files
    // across a multi-member workspace (staticlib + cdylib + bin) AND skip redundant
    // standalone staticlib archive when `build_archive_targets == false`!
    {
        const auto irim_ws = tmp->path() / "irim_inc_ws";
        const auto lib_dir = irim_ws / "crates" / "my-lib";
        const auto ffi_dir = irim_ws / "crates" / "my-ffi";
        const auto app_dir = irim_ws / "crates" / "my-app";

        ctx.expect(argo::fs::create_directories(lib_dir / "src").has_value(), "mkdir my-lib/src");
        ctx.expect(argo::fs::create_directories(lib_dir / "tests").has_value(),
                   "mkdir my-lib/tests");
        ctx.expect(argo::fs::create_directories(ffi_dir / "src").has_value(), "mkdir my-ffi/src");
        ctx.expect(argo::fs::create_directories(ffi_dir / "tests").has_value(),
                   "mkdir my-ffi/tests");
        ctx.expect(argo::fs::create_directories(app_dir / "src").has_value(), "mkdir my-app/src");
        ctx.expect(argo::fs::create_directories(app_dir / "tests").has_value(),
                   "mkdir my-app/tests");

        ctx.expect(argo::fs::write_text_file(
                       irim_ws / "Argo.toml",
                       "[workspace]\n"
                       "members = [\"crates/my-lib\", \"crates/my-ffi\", \"crates/my-app\"]\n\n"
                       "[workspace.package]\n"
                       "version = \"0.1.0\"\n"
                       "edition = \"23\"\n")
                       .has_value(),
                   "write irim_ws Argo.toml");

        const std::string lib_extra_flag = msvc_flags ? "/DLIB_EXTRA=1" : "-DLIB_EXTRA=1";
        ctx.expect(argo::fs::write_text_file(
                       lib_dir / "Argo.toml",
                       std::format("[package]\n"
                                   "name = \"my-lib\"\n"
                                   "version = {{ workspace = true }}\n"
                                   "edition = {{ workspace = true }}\n\n"
                                   "[lib]\n"
                                   "crate-type = [\"staticlib\"]\n\n"
                                   "[build]\n"
                                   "flags = [\"{}\"]\n",
                                   lib_extra_flag))
                       .has_value(),
                   "write my-lib Argo.toml");
        ctx.expect(argo::fs::write_text_file(lib_dir / "src" / "calc.hpp",
                                             "#pragma once\nint my_lib_calc(int x);\n")
                       .has_value(),
                   "write my-lib/src/calc.hpp");
        ctx.expect(argo::fs::write_text_file(
                       lib_dir / "src" / "calc.cpp",
                       "#include \"calc.hpp\"\n"
                       "int my_lib_calc(int x) { return x + LIB_EXTRA; }\n")
                       .has_value(),
                   "write my-lib/src/calc.cpp");
        ctx.expect(argo::fs::write_text_file(
                       lib_dir / "tests" / "lib_test.cpp",
                       "#include \"calc.hpp\"\n"
                       "int main() { return my_lib_calc(41) == 42 ? 0 : 1; }\n")
                       .has_value(),
                   "write my-lib/tests/lib_test.cpp");

        ctx.expect(argo::fs::write_text_file(
                       ffi_dir / "Argo.toml",
                       "[package]\n"
                       "name = \"my-ffi\"\n"
                       "version = { workspace = true }\n"
                       "edition = { workspace = true }\n\n"
                       "[lib]\n"
                       "crate-type = [\"cdylib\"]\n\n"
                       "[dependencies]\n"
                       "my-lib = { path = \"../my-lib\" }\n")
                       .has_value(),
                   "write my-ffi Argo.toml");
        ctx.expect(argo::fs::write_text_file(
                       ffi_dir / "src" / "ffi.cpp",
                       "#include \"../../my-lib/src/calc.hpp\"\n"
                       "#ifdef _WIN32\n"
                       "#define MY_FFI_EXPORT __declspec(dllexport)\n"
                       "#else\n"
                       "#define MY_FFI_EXPORT\n"
                       "#endif\n"
                       "extern \"C\" MY_FFI_EXPORT int ffi_val() { "
                       "return my_lib_calc(9); }\n")
                       .has_value(),
                   "write my-ffi/src/ffi.cpp");
        ctx.expect(argo::fs::write_text_file(
                       ffi_dir / "tests" / "ffi_test.cpp",
                       "extern \"C\" int ffi_val();\n"
                       "int main() { return ffi_val() == 10 ? 0 : 1; }\n")
                       .has_value(),
                   "write my-ffi/tests/ffi_test.cpp");

        const std::string app_extra_flag = msvc_flags ? "/DAPP_EXTRA=2" : "-DAPP_EXTRA=2";
        ctx.expect(argo::fs::write_text_file(
                       app_dir / "Argo.toml",
                       std::format("[package]\n"
                                   "name = \"my-app\"\n"
                                   "version = {{ workspace = true }}\n"
                                   "edition = {{ workspace = true }}\n\n"
                                   "[dependencies]\n"
                                   "my-lib = {{ path = \"../my-lib\" }}\n\n"
                                   "[build]\n"
                                   "flags = [\"{}\"]\n",
                                   app_extra_flag))
                       .has_value(),
                   "write my-app Argo.toml");
        ctx.expect(argo::fs::write_text_file(
                       app_dir / "src" / "main.cpp",
                       "#include \"../../my-lib/src/calc.hpp\"\n"
                       "int main() { return my_lib_calc(APP_EXTRA) == 3 ? 0 : 1; }\n")
                       .has_value(),
                   "write my-app/src/main.cpp");
        ctx.expect(argo::fs::write_text_file(
                       app_dir / "tests" / "app_test.cpp",
                       "#include \"../../my-lib/src/calc.hpp\"\n"
                       "int main() { return my_lib_calc(APP_EXTRA) == 3 ? 0 : 1; }\n")
                       .has_value(),
                   "write my-app/tests/app_test.cpp");

        auto run_irim_workspace_pass = [&](argo::process::ProcessRunner& runr) {
            const auto loaded = argo::build::load_workspace(irim_ws);
            ctx.expect(loaded.has_value(), "load irim_ws workspace");
            if (!loaded) {
                return;
            }
            for (const auto& member : loaded->members) {
                const auto base_opts = argo::build::resolve_compile_options(
                    member.manifest, BuildProfile::Debug, member.root_dir, real_tc.toolchain_id(),
                    msvc_flags);

                argo::build::BuildExecOptions exec;
                exec.target_root_override = irim_ws / "target";
                exec.lockfile_dir = irim_ws;
                exec.write_lockfile = false;
#ifdef _WIN32
                auto pass_opts = base_opts;
                pass_opts.flags.push_back(msvc_flags ? "/DIRIM_WIN_PASS=1" : "-DIRIM_WIN_PASS=1");
                exec.profile_subdir_override = "irim-asan";
                exec.compile_opts_override = std::move(pass_opts);
#else
                const auto passes = argo::build::build_irim_passes(
                    base_opts, argo::build::IrimMode::StrictAsanUbsan);
                ctx.expect_eq(passes.size(), std::size_t{1}, "1 asan irim pass");
                const auto& pass = passes.front();
                exec.profile_subdir_override = pass.target_subdir;
                exec.compile_opts_override = pass.opts;
                exec.env_overrides =
                    std::map<std::string, std::string>(pass.env.begin(), pass.env.end());
#endif

                const auto sum = argo::build::test_project(member.root_dir, BuildProfile::Debug, "",
                                                           real_tc, runr, 2, exec);
                ctx.expect(sum.has_value(),
                           sum ? ("irim test_project ok for " + member.name)
                               : ("irim test_project failed for " + member.name + ": " +
                                  sum.error()));
                if (sum) {
                    ctx.expect_eq(sum->passed, 1, "1 test passed for " + member.name);
                    ctx.expect_eq(sum->failed, 0, "0 tests failed for " + member.name);
                }
            }
        };

        // Run 1: cold irim pass across all 3 workspace members
        RecordingNativeRunner run1_counter;
        run_irim_workspace_pass(run1_counter);

        // Verify standalone staticlib archive for my-lib was skipped
        argo::build::BuildExecOptions irim_prof_exec;
        irim_prof_exec.target_root_override = irim_ws / "target";
        irim_prof_exec.profile_subdir_override = "irim-asan";
        const auto irim_prof_dir = argo::build::compute_profile_dir(
            irim_ws, BuildProfile::Debug, irim_prof_exec, real_tc.toolchain_id());
        const auto my_lib_static =
            irim_prof_dir / real_tc.static_lib_filename("my_lib");
        const auto my_ffi_shared =
            irim_prof_dir / real_tc.shared_lib_filename("my_ffi");
        bool saw_standalone_ar = false;
        for (const auto& cmd : run1_counter.recorded) {
            if (cmd.args.size() >= 2 && cmd.args[0] == "ar" && cmd.args[1] == "rcs") {
                saw_standalone_ar = true;
            }
            for (const auto& arg : cmd.args) {
                if (arg.contains(my_lib_static.string())) {
                    saw_standalone_ar = true;
                }
            }
        }
        ctx.expect(!saw_standalone_ar,
                   "test_project skips redundant standalone staticlib archive");
        ctx.expect(!argo::fs::exists(my_lib_static).value_or(false),
                   "standalone my_lib staticlib is not created during test_project/irim");
        ctx.expect(argo::fs::exists(my_ffi_shared).value_or(false),
                   "cdylib my_ffi shared lib IS still built during test_project/irim");

        // Run 2: immediate repeat irim pass MUST run ZERO compile/link/archive commands!
        RecordingNativeRunner run2_counter;
        run_irim_workspace_pass(run2_counter);

        std::size_t run2_compile_or_ar_cmds = 0;
        for (const auto& cmd : run2_counter.recorded) {
            if (cmd.args.empty()) {
                continue;
            }
            const std::string tool = to_ascii_lower_local(
                std::filesystem::path(cmd.args[0]).filename().string());
            if (tool.contains("clang") || tool == "ar" || tool == "cl" || tool == "cl.exe" ||
                tool == "link" || tool == "link.exe" || tool == "lib" || tool == "lib.exe" ||
                tool.contains("lld") || tool.contains("llvm-lib")) {
                ++run2_compile_or_ar_cmds;
            }
        }
        ctx.expect_eq(run2_compile_or_ar_cmds, std::size_t{0},
                      "repeat irim run executes ZERO compiler/linker/archive commands "
                      "across workspace members");
    }

    // Issue #14: Windows `argo irim` with `[workspace.lints.cxx]` (MSVC lint translation
    // without GNU flag leaks + live clang-cl & Windows clang ASan+UBSan execution)
    {
        const auto ws14 = tmp->path() / "irim_issue14_ws";
        const auto foo_dir = ws14 / "crates" / "foo";
        ctx.expect(argo::fs::create_directories(foo_dir / "src").has_value(),
                   "mkdir issue14 foo/src");
        ctx.expect(argo::fs::create_directories(foo_dir / "tests").has_value(),
                   "mkdir issue14 foo/tests");

        ctx.expect(argo::fs::write_text_file(
                       ws14 / "Argo.toml",
                       "[workspace]\n"
                       "members = [\"crates/foo\"]\n\n"
                       "[workspace.lints.cxx]\n"
                       "all = \"warn\"\n"
                       "extra = \"warn\"\n"
                       "shadow = \"warn\"\n")
                       .has_value(),
                   "write issue14 workspace Argo.toml");
        ctx.expect(argo::fs::write_text_file(
                       foo_dir / "Argo.toml",
                       "[package]\n"
                       "name = \"foo\"\n"
                       "version = \"0.1.0\"\n"
                       "edition = \"23\"\n\n"
                       "[lints]\n"
                       "workspace = true\n")
                       .has_value(),
                   "write issue14 foo Argo.toml");
        ctx.expect(argo::fs::write_text_file(
                       foo_dir / "src" / "foo.cppm",
                       "export module foo;\n"
                       "import std;\n"
                       "export int foo_sum(std::span<const int> xs) {\n"
                       "    int sum = 0;\n"
                       "    for (int v : xs) { sum += v; }\n"
                       "    return sum;\n"
                       "}\n")
                       .has_value(),
                   "write issue14 foo.cppm");
        ctx.expect(argo::fs::write_text_file(
                       foo_dir / "tests" / "test_foo.cpp",
                       "import std;\n"
                       "import foo;\n"
                       "int main() {\n"
                       "    std::vector<int> xs{10, 20, 12};\n"
                       "    return foo_sum(xs) == 42 ? 0 : 1;\n"
                       "}\n")
                       .has_value(),
                   "write issue14 test_foo.cpp");
        ctx.expect(argo::fs::write_text_file(
                       foo_dir / "tests" / "test_format_float.cpp",
                       "import std;\n"
                       "int main() {\n"
                       "    auto s = std::format(\"{:.2f}\", 1.5);\n"
                       "    return s.empty() ? 1 : 0;\n"
                       "}\n")
                       .has_value(),
                   "write issue14 test_format_float.cpp");

        // 1. MSVC lint resolution + irim pass must emit MSVC flags and ZERO GNU flags
        const auto loaded_msvc = argo::build::load_workspace(
            ws14, argo::manifest::host_target_context("msvc"));
        ctx.expect(loaded_msvc.has_value() && loaded_msvc->members.size() == 1,
                   "load issue14 workspace for MSVC");
        if (loaded_msvc && loaded_msvc->members.size() == 1) {
            const auto& member = loaded_msvc->members.front();
            const auto msvc_base = argo::build::resolve_compile_options(
                member.manifest, BuildProfile::Debug, member.root_dir, "msvc",
                /*uses_msvc_flags=*/true);
            const auto msvc_passes = argo::build::build_irim_passes(
                msvc_base, argo::build::IrimMode::StrictAsanUbsan, "msvc", /*is_windows=*/true);
            ctx.expect_eq(msvc_passes.size(), std::size_t{1}, "MSVC irim pass emitted");
            if (msvc_passes.size() == 1) {
                const auto& fl = msvc_passes[0].opts.flags;
                const bool leaked_gnu = std::ranges::any_of(fl, [](const std::string& f) {
                    return f == "-Wall" || f == "-Wextra" || f == "-Wshadow";
                });
                ctx.expect(!leaked_gnu,
                           "MSVC irim pass never leaks GNU -Wall/-Wextra/-Wshadow flags");
                ctx.expect(std::ranges::find(fl, "/fsanitize=address") != fl.end(),
                           "MSVC irim pass emits /fsanitize=address");
            }
        }

#ifdef _WIN32
        // 2. Live Windows clang-cl ASan+UBSan irim pass (compile + driver link + execute)
        if (auto ccl_cfg = argo::toolchain::discover_clang_cl_config(real_runner)) {
            ccl_cfg->use_global_std_cache = false;
            const argo::toolchain::ClangClToolchain ccl_tc(*ccl_cfg);
            const auto loaded_ccl = argo::build::load_workspace(
                ws14, argo::manifest::host_target_context("clang-cl"));
            ctx.expect(loaded_ccl.has_value() && loaded_ccl->members.size() == 1,
                       "load issue14 workspace for clang-cl");
            if (loaded_ccl && loaded_ccl->members.size() == 1) {
                const auto& member = loaded_ccl->members.front();
                const auto base_opts = argo::build::resolve_compile_options(
                    member.manifest, BuildProfile::Debug, member.root_dir, ccl_tc.toolchain_id(),
                    ccl_tc.uses_msvc_flags());
                const auto passes = argo::build::build_irim_passes(
                    base_opts, argo::build::IrimMode::StrictAsanUbsan, ccl_tc.toolchain_id(),
                    /*is_windows=*/true);
                ctx.expect_eq(passes.size(), std::size_t{1}, "clang-cl irim emits 1 pass");
                if (passes.size() == 1) {
                    argo::build::BuildExecOptions exec;
                    exec.target_root_override = ws14 / "target-clang-cl";
                    exec.lockfile_dir = ws14;
                    exec.write_lockfile = false;
                    exec.toolchain_name = "clang-cl";
                    exec.profile_subdir_override = passes[0].target_subdir;
                    exec.compile_opts_override = passes[0].opts;
                    exec.env_overrides = std::map<std::string, std::string>(
                        passes[0].env.begin(), passes[0].env.end());
                    const auto sum = argo::build::test_project(
                        member.root_dir, BuildProfile::Debug, "", ccl_tc, real_runner, 2, exec);
                    ctx.expect(sum.has_value(),
                               sum ? "live clang-cl irim test_project succeeded"
                                   : ("live clang-cl irim test_project failed: " + sum.error()));
                    if (sum) {
                        ctx.expect_eq(sum->passed, 2,
                                      "live clang-cl irim tests (foo + std::format float) passed");
                        ctx.expect_eq(sum->failed, 0, "live clang-cl irim 0 failures");
                    }
                }
            }
        }

        // 3. Live Windows clang (clang++.exe MSVC ABI) ASan+UBSan irim pass
        if (auto win_clang_cfg = argo::toolchain::discover_clang_config()) {
            win_clang_cfg->use_global_std_cache = false;
            const argo::toolchain::ClangToolchain win_clang_tc(*win_clang_cfg);
            const auto loaded_cl = argo::build::load_workspace(
                ws14, argo::manifest::host_target_context("clang"));
            ctx.expect(loaded_cl.has_value() && loaded_cl->members.size() == 1,
                       "load issue14 workspace for Windows clang");
            if (loaded_cl && loaded_cl->members.size() == 1) {
                const auto& member = loaded_cl->members.front();
                const auto base_opts = argo::build::resolve_compile_options(
                    member.manifest, BuildProfile::Debug, member.root_dir,
                    win_clang_tc.toolchain_id(), win_clang_tc.uses_msvc_flags());
                const auto passes = argo::build::build_irim_passes(
                    base_opts, argo::build::IrimMode::StrictAsanUbsan, win_clang_tc.toolchain_id(),
                    /*is_windows=*/true);
                ctx.expect_eq(passes.size(), std::size_t{1}, "Win clang irim emits 1 pass");
                if (passes.size() == 1) {
                    argo::build::BuildExecOptions exec;
                    exec.target_root_override = ws14 / "target-clang";
                    exec.lockfile_dir = ws14;
                    exec.write_lockfile = false;
                    exec.toolchain_name = "clang";
                    exec.profile_subdir_override = passes[0].target_subdir;
                    exec.compile_opts_override = passes[0].opts;
                    exec.env_overrides = std::map<std::string, std::string>(
                        passes[0].env.begin(), passes[0].env.end());
                    const auto sum = argo::build::test_project(
                        member.root_dir, BuildProfile::Debug, "", win_clang_tc, real_runner, 2,
                        exec);
                    ctx.expect(sum.has_value(),
                               sum ? "live Win clang irim test_project succeeded"
                                   : ("live Win clang irim test_project failed: " + sum.error()));
                    if (sum) {
                        ctx.expect_eq(sum->passed, 2,
                                      "live Win clang irim tests (foo + std::format float) passed");
                        ctx.expect_eq(sum->failed, 0, "live Win clang irim 0 failures");
                    }
                }
            }
        }
#endif
    }

    return ctx.summary();
}
