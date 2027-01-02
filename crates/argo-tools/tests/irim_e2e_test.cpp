import std;
import argo.test;
import argo.test.support;
import argo.build.irim;
import argo.build.ops;
import argo.build.test;
import argo.build.workspace;
import argo.fs;
import argo.process;
import argo.process.native;
import argo.toolchain;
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
        const auto my_lib_static =
            irim_ws / "target" / "irim-asan" / real_tc.static_lib_filename("my_lib");
        const auto my_ffi_shared =
            irim_ws / "target" / "irim-asan" / real_tc.shared_lib_filename("my_ffi");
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

    return ctx.summary();
}
