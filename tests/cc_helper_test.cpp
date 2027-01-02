import std;
import argo.cc;
import argo.fs;
import argo.process;
import argo.test;
import argo.toolchain.vs_env;

namespace {

class RecordingRunner final : public argo::process::ProcessRunner {
  public:
    std::vector<argo::process::CommandSpec> recorded;
    int next_exit_code = 0;
    std::string next_output = {};
    std::function<int(const argo::process::CommandSpec&)> handler = {};

    std::expected<argo::process::ProcessResult, std::string>
    run(const argo::process::CommandSpec& spec) override {
        recorded.push_back(spec);
        const int code = handler ? handler(spec) : next_exit_code;
        return argo::process::ProcessResult{code, next_output, next_output, {}};
    }
};

[[nodiscard]] bool has_arg(const std::vector<std::string>& args, std::string_view needle) {
    return std::ranges::find(args, needle) != args.end();
}

} // namespace

int main() {
    argo::test::Context ctx;

    // 1. Mocked Build argv + directives verification
    {
        auto tmp = argo::test::TempDir::create("cc-mock");
        ctx.expect(tmp.has_value(), "create temp dir for mocked cc::Build");
        if (tmp) {
            const auto out = tmp->path() / "out";
            const std::array<std::filesystem::path, 2> extra_files = {
                tmp->path() / "b.c",
                tmp->path() / "c.c",
            };

            RecordingRunner runner;
            argo::cc::Build b;
            b.file(tmp->path() / "a.c")
                .files(extra_files)
                .include(tmp->path() / "include")
                .define("ENABLE_FAST")
                .define("VERSION", "42")
                .flag("-fno-strict-aliasing")
                .cpp(false)
                .std_ver("c17")
                .opt_level(2)
                .debug(true)
                .pic(true)
                .warnings(true)
                .compiler("clang-21")
                .archiver("ar")
                .out_dir(out)
                .emit_stdout(false);

            auto planned = b.plan_commands("mylib");
            ctx.expect(planned.has_value(), "plan_commands succeeds");
            if (planned) {
                ctx.expect_eq(planned->size(), std::size_t{4}, "3 compiles + 1 ar rcs");
            }

            auto res = b.compile("mylib", runner);
            ctx.expect(res.has_value(), "mocked compile succeeds");
            if (res) {
                ctx.expect_eq(runner.recorded.size(), std::size_t{4},
                              "runner executed 3 compiles + 1 archive");
                const auto& c0 = runner.recorded[0].args;
                ctx.expect(c0.size() >= 10 && c0[0] == "clang-21", "compiler binary is clang-21");
                ctx.expect(has_arg(c0, "-x") && has_arg(c0, "c"), "C mode selected");
                ctx.expect(has_arg(c0, "-std=c17"), "C17 standard passed");
                ctx.expect(has_arg(c0, "-O2"), "opt level -O2 passed");
                ctx.expect(has_arg(c0, "-g"), "debug -g passed");
                ctx.expect(has_arg(c0, "-fPIC"), "-fPIC passed");
                ctx.expect(has_arg(c0, "-Wall") && has_arg(c0, "-Wextra"), "warnings passed");
                ctx.expect(has_arg(c0, "-I" + (tmp->path() / "include").string()), "include dir");
                ctx.expect(has_arg(c0, "-DENABLE_FAST"), "bare define");
                ctx.expect(has_arg(c0, "-DVERSION=42"), "key=value define");
                ctx.expect(has_arg(c0, "-fno-strict-aliasing"), "custom flag");

                const auto& ar_cmd = runner.recorded[3].args;
                ctx.expect(ar_cmd.size() == 6 && ar_cmd[0] == "ar" && ar_cmd[1] == "rcs",
                           "ar rcs standalone archive command");
                ctx.expect_eq(ar_cmd[2], (out / "libmylib.a").string(), "archive output path");

                ctx.expect_eq(res->artifact_path.string(), (out / "libmylib.a").string(),
                              "artifact_path matches");
                ctx.expect_eq(res->directives.size(), std::size_t{5},
                              "2 link directives + 3 rerun-if-changed directives");
                ctx.expect_eq(res->directives[0], "argo:link-search=native=" + out.string(),
                              "link-search directive exact");
                ctx.expect_eq(res->directives[1], std::string("argo:link-lib=static=mylib"),
                              "link-lib directive exact");
                ctx.expect_eq(res->directives[2],
                              "argo:rerun-if-changed=" + (tmp->path() / "a.c").string(),
                              "rerun-if-changed for a.c");
            }

            // 1b. Mocked MSVC (`cl.exe` + `lib.exe`) argv + `.obj`/`.lib` verification
            RecordingRunner msvc_runner;
            argo::cc::Build mb;
            mb.file(tmp->path() / "a.c")
                .include(tmp->path() / "include")
                .define("ENABLE_FAST")
                .define("VERSION", "42")
                .flag("/wd4996")
                .cpp(false)
                .std_ver("c17")
                .opt_level(2)
                .debug(true)
                .warnings(true)
                .compiler("cl.exe")
                .archiver("lib.exe")
                .out_dir(out)
                .emit_stdout(false);

            auto mres = mb.compile("mylib", msvc_runner);
            ctx.expect(mres.has_value(), "mocked MSVC compile succeeds");
            if (mres) {
                ctx.expect_eq(msvc_runner.recorded.size(), std::size_t{2},
                              "MSVC runner executed 1 compile + 1 lib.exe archive");
                const auto& mc = msvc_runner.recorded[0].args;
                ctx.expect(!mc.empty() && mc[0] == "cl.exe", "MSVC compiler binary is cl.exe");
                ctx.expect(has_arg(mc, "/nologo") && has_arg(mc, "/utf-8"),
                           "MSVC passes /nologo /utf-8");
                ctx.expect(has_arg(mc, "/TC") && has_arg(mc, "/std:c17"),
                           "MSVC passes /TC /std:c17");
                ctx.expect(has_arg(mc, "/O2") && has_arg(mc, "/Z7") && has_arg(mc, "/W4"),
                           "MSVC passes /O2 /Z7 /W4");
                ctx.expect(has_arg(mc, "/I" + (tmp->path() / "include").string()),
                           "MSVC /I include dir");
                ctx.expect(has_arg(mc, "/DENABLE_FAST") && has_arg(mc, "/DVERSION=42"),
                           "MSVC /D defines");
                ctx.expect(has_arg(mc, "/c") && has_arg(mc, "/wd4996"),
                           "MSVC /c and custom flag");
                const bool has_fo_obj = std::ranges::any_of(mc, [](const std::string& a) {
                    return a.starts_with("/Fo") && a.ends_with(".obj");
                });
                ctx.expect(has_fo_obj, "MSVC emits /Fo<...>.obj");

                const auto& ml = msvc_runner.recorded[1].args;
                ctx.expect(ml.size() == 4 && ml[0] == "lib.exe" && ml[1] == "/nologo",
                           "lib.exe /nologo command");
                ctx.expect_eq(ml[2], "/OUT:" + (out / "mylib.lib").string(),
                              "lib.exe /OUT:<out>/mylib.lib");
                ctx.expect_eq(mres->artifact_path.string(), (out / "mylib.lib").string(),
                              "MSVC artifact_path is mylib.lib");
            }

            // 1c. MSVC flag_if_supported rejects D9002 unknown option warnings
            RecordingRunner msvc_probe_runner;
            msvc_probe_runner.handler = [&](const argo::process::CommandSpec& spec) {
                if (has_arg(spec.args, "/bogus")) {
                    msvc_probe_runner.next_output = "cl : Command line warning D9002 : ignoring "
                                                    "unknown option '/bogus'\n";
                } else {
                    msvc_probe_runner.next_output.clear();
                }
                return 0;
            };
            argo::cc::Build mprobe;
            mprobe.file(tmp->path() / "a.c")
                .compiler("cl.exe")
                .archiver("lib.exe")
                .out_dir(out)
                .emit_stdout(false)
                .flag_if_supported("/W4", msvc_probe_runner)
                .flag_if_supported("/bogus", msvc_probe_runner);
            auto mprobe_cmds = mprobe.plan_commands("mprobe");
            ctx.expect(mprobe_cmds.has_value() && !mprobe_cmds->empty(),
                       "MSVC flag_if_supported plan succeeds");
            if (mprobe_cmds && !mprobe_cmds->empty()) {
                ctx.expect(has_arg((*mprobe_cmds)[0], "/W4"), "MSVC supported flag kept");
                ctx.expect(!has_arg((*mprobe_cmds)[0], "/bogus"),
                           "MSVC D9002 unknown option dropped");
            }
        }
    }

    // 2. C++ mode & flag_if_supported
    {
        auto tmp = argo::test::TempDir::create("cc-cpp-mode");
        ctx.expect(tmp.has_value(), "create temp dir for cpp mode");
        if (tmp) {
            RecordingRunner probe_runner;
            probe_runner.handler = [](const argo::process::CommandSpec& spec) {
                return has_arg(spec.args, "-Wall") ? 0 : 1;
            };

            argo::cc::Build b;
            b.file(tmp->path() / "mod.cpp")
                .cpp(true)
                .std_ver("c++23")
                .pic(false)
                .compiler("clang++-21")
                .out_dir(tmp->path() / "out")
                .emit_stdout(false)
                .flag_if_supported("-Wall", probe_runner)
                .flag_if_supported("-fnot-a-real-flag", probe_runner);

            auto planned = b.plan_commands("cppmod");
            ctx.expect(planned.has_value(), "cpp mode plan succeeds");
            if (planned && !planned->empty()) {
                const auto& c0 = (*planned)[0];
                ctx.expect(has_arg(c0, "c++") && has_arg(c0, "-std=c++23"), "C++23 flags");
                ctx.expect(!has_arg(c0, "-fPIC"), "pic(false) omits -fPIC");
                ctx.expect(has_arg(c0, "-Wall"), "supported flag kept");
                ctx.expect(!has_arg(c0, "-fnot-a-real-flag"), "unsupported flag dropped");
            }

            // Windows GNU-driver clang++ + llvm-lib emits matching -fms-runtime-lib=* CRT flag
            // for Debug/Release unless overridden by user flags
            argo::cc::Build win_clang_dbg;
            win_clang_dbg.cpp(true)
                .file("mod.cpp")
                .std_ver("c++23")
                .debug(true)
                .compiler("clang++.exe")
                .archiver("llvm-lib.exe")
                .out_dir(tmp->path() / "out_wclang_dbg")
                .emit_stdout(false);
            auto wcd_plan = win_clang_dbg.plan_commands("wcd");
            ctx.expect(wcd_plan.has_value() && !wcd_plan->empty(),
                       "Windows clang++ Debug plan succeeds");
            if (wcd_plan && !wcd_plan->empty()) {
                ctx.expect(has_arg((*wcd_plan)[0], "-fms-runtime-lib=dll_dbg"),
                           "Windows clang++ Debug emits -fms-runtime-lib=dll_dbg");
                ctx.expect(!has_arg((*wcd_plan)[0], "-fPIC"),
                           "Windows clang++ omits -fPIC when archiving with llvm-lib");
            }

            argo::cc::Build win_clang_rel;
            win_clang_rel.cpp(true)
                .file("mod.cpp")
                .std_ver("c++23")
                .debug(false)
                .opt_level(2)
                .compiler("clang++.exe")
                .archiver("llvm-lib.exe")
                .out_dir(tmp->path() / "out_wclang_rel")
                .emit_stdout(false);
            auto wcr_plan = win_clang_rel.plan_commands("wcr");
            ctx.expect(wcr_plan.has_value() && !wcr_plan->empty(),
                       "Windows clang++ Release plan succeeds");
            if (wcr_plan && !wcr_plan->empty()) {
                ctx.expect(has_arg((*wcr_plan)[0], "-fms-runtime-lib=dll"),
                           "Windows clang++ Release emits -fms-runtime-lib=dll");
            }

            argo::cc::Build win_clang_custom;
            win_clang_custom.cpp(true)
                .file("mod.cpp")
                .debug(true)
                .compiler("clang++.exe")
                .archiver("llvm-lib.exe")
                .flag("-fms-runtime-lib=static")
                .out_dir(tmp->path() / "out_wclang_custom")
                .emit_stdout(false);
            auto wcc_plan = win_clang_custom.plan_commands("wcc");
            ctx.expect(wcc_plan.has_value() && !wcc_plan->empty(),
                       "Windows clang++ explicit CRT plan succeeds");
            if (wcc_plan && !wcc_plan->empty()) {
                ctx.expect(has_arg((*wcc_plan)[0], "-fms-runtime-lib=static"),
                           "explicit -fms-runtime-lib=static preserved");
                ctx.expect(!has_arg((*wcc_plan)[0], "-fms-runtime-lib=dll_dbg"),
                           "explicit -fms-runtime-lib=static suppresses default dll_dbg");
            }
        }
    }

    // 3. Build validation & error propagation
    {
        auto tmp = argo::test::TempDir::create("cc-errors");
        ctx.expect(tmp.has_value(), "create temp dir for error tests");
        if (tmp) {
            RecordingRunner runner;
            argo::cc::Build empty_files;
            empty_files.out_dir(tmp->path()).emit_stdout(false);
            ctx.expect(!empty_files.compile("foo", runner).has_value(),
                       "rejects Build with no source files");

            argo::cc::Build bad_name;
            bad_name.file("a.c").out_dir(tmp->path()).emit_stdout(false);
            ctx.expect(!bad_name.compile("../evil", runner).has_value(),
                       "rejects path traversal in lib name");
            ctx.expect(!bad_name.compile("", runner).has_value(), "rejects empty lib name");

            argo::cc::Build bad_opt;
            bad_opt.file("a.c").opt_level(9).out_dir(tmp->path()).emit_stdout(false);
            ctx.expect(!bad_opt.compile("foo", runner).has_value(), "rejects opt_level > 3");

            RecordingRunner failing_runner;
            failing_runner.next_exit_code = 1;
            failing_runner.next_output = "syntax error in a.c";
            argo::cc::Build failing_build;
            failing_build.file("a.c").out_dir(tmp->path()).emit_stdout(false);
            auto fail_res = failing_build.compile("foo", failing_runner);
            ctx.expect(!fail_res.has_value(), "propagates non-zero compiler exit");
            if (!fail_res) {
                ctx.expect(fail_res.error().find("syntax error in a.c") != std::string::npos,
                           "error message preserves compiler output");
            }
        }
    }

    // 4. Mocked CMakeBuild argv + directives verification
    {
        auto tmp = argo::test::TempDir::create("cc-cmake-mock");
        ctx.expect(tmp.has_value(), "create temp dir for CMakeBuild");
        if (tmp) {
            const auto src_dir = tmp->path() / "vendor";
            const auto out_dir = tmp->path() / "out";
            RecordingRunner runner;
            argo::cc::CMakeBuild cb;
            cb.source_dir(src_dir)
                .define("BUILD_SHARED_LIBS", "OFF")
                .define("ENABLE_TESTS", "OFF")
                .target("zstd_static")
                .build_type("Release")
                .generator("Ninja")
                .jobs(4)
                .out_dir(out_dir)
                .emit_stdout(false);

            auto res = cb.build(runner);
            ctx.expect(res.has_value(), "mocked CMakeBuild succeeds");
            if (res) {
                ctx.expect_eq(runner.recorded.size(), std::size_t{2},
                              "cmake configure + cmake --build");
                const auto& cfg = runner.recorded[0].args;
                ctx.expect(cfg[0] == "cmake" && has_arg(cfg, "-S") &&
                               has_arg(cfg, src_dir.string()),
                           "cmake -S <source_dir>");
                ctx.expect(has_arg(cfg, "-B") && has_arg(cfg, (out_dir / "cmake-build").string()),
                           "cmake -B <out_dir>/cmake-build");
                ctx.expect(has_arg(cfg, "-G") && has_arg(cfg, "Ninja"), "-G Ninja");
                ctx.expect(has_arg(cfg, "-DCMAKE_BUILD_TYPE=Release"), "Release build type");
                ctx.expect(has_arg(cfg, "-DBUILD_SHARED_LIBS=OFF"), "define forwarded");

                const auto& bld = runner.recorded[1].args;
                ctx.expect(bld[0] == "cmake" && has_arg(bld, "--build"), "cmake --build");
#ifdef _WIN32
                ctx.expect(has_arg(bld, "--config") && has_arg(bld, "Release"),
                           "Windows CMakeBuild passes --config Release on --build");
#endif
                ctx.expect(has_arg(bld, "--target") && has_arg(bld, "zstd_static"), "--target");
                ctx.expect(has_arg(bld, "--parallel") && has_arg(bld, "4"), "--parallel 4");

                ctx.expect_eq(res->directives.size(), std::size_t{2},
                              "CMakeBuild emits 2 directives");
                ctx.expect_eq(res->directives[0],
                              "argo:rerun-if-changed=" + (src_dir / "CMakeLists.txt").string(),
                              "rerun-if-changed CMakeLists.txt");
                ctx.expect_eq(res->directives[1],
                              "argo:link-search=native=" + (out_dir / "cmake-build").string(),
                              "link-search points to cmake build dir");
            }

            // Multi-config Visual Studio generator + install passes --config on both build/install
            RecordingRunner vs_cmake_runner;
            argo::cc::CMakeBuild vs_cb;
            vs_cb.source_dir(src_dir)
                .build_type("Release")
                .generator("Visual Studio 17 2022")
                .install(true)
                .out_dir(out_dir)
                .emit_stdout(false);
            auto vs_res = vs_cb.build(vs_cmake_runner);
            ctx.expect(vs_res.has_value(), "multi-config VS CMakeBuild succeeds");
            if (vs_res && vs_cmake_runner.recorded.size() == 3) {
                const auto& vs_bld = vs_cmake_runner.recorded[1].args;
                const auto& vs_inst = vs_cmake_runner.recorded[2].args;
                ctx.expect(has_arg(vs_bld, "--config") && has_arg(vs_bld, "Release"),
                           "VS CMakeBuild passes --config Release on --build");
                ctx.expect(has_arg(vs_inst, "--config") && has_arg(vs_inst, "Release"),
                           "VS CMakeBuild passes --config Release on --install");
            }

            argo::cc::CMakeBuild missing_src;
            missing_src.out_dir(out_dir).emit_stdout(false);
            ctx.expect(!missing_src.build(runner).has_value(),
                       "CMakeBuild rejects empty source_dir");
        }
    }

    // 5. Real live compile of a tiny .c file into tiny.lib (Windows) or libtiny.a (POSIX)
    {
        auto tmp = argo::test::TempDir::create("cc-live");
        ctx.expect(tmp.has_value(), "create temp dir for live C compile");
        if (tmp) {
            const auto inc_dir = tmp->path() / "inc";
            const auto out_dir = tmp->path() / "out";
            ctx.expect(argo::fs::create_directories(inc_dir).has_value(), "create inc dir");

            const auto hdr_path = inc_dir / "tiny.h";
            const auto src_path = tmp->path() / "tiny.c";
            ctx.expect(
                argo::fs::write_text_file(hdr_path, "#pragma once\nint tiny_add(int a, int b);\n")
                    .has_value(),
                "write tiny.h");
            ctx.expect(argo::fs::write_text_file(src_path,
                                                 "#include \"tiny.h\"\nint tiny_add(int a, int "
                                                 "b) { return a + b + TINY_BIAS; }\n")
                           .has_value(),
                       "write tiny.c");

            argo::cc::Build live;
            live.file(src_path)
                .include(inc_dir)
                .define("TINY_BIAS", "7")
                .std_ver("c17")
                .opt_level(1)
                .pic(true)
                .out_dir(out_dir)
                .emit_stdout(false);

            auto res = live.compile("tiny");
            ctx.expect(res.has_value(),
                       res ? "live compile of tiny.c succeeds"
                           : ("live compile failed: " + res.error()));
            if (res) {
#ifdef _WIN32
                const auto expected_a = out_dir / "tiny.lib";
#else
                const auto expected_a = out_dir / "libtiny.a";
#endif
                ctx.expect_eq(res->artifact_path.string(), expected_a.string(),
                              "live artifact path matches platform static library name");
                const auto ex = argo::fs::exists(expected_a);
                ctx.expect(ex.has_value() && *ex, "live static archive exists on disk");
                const auto meta = argo::fs::file_meta(expected_a);
                ctx.expect(meta.has_value() && meta->size > 8, "live static archive is non-empty");
                const auto bytes = argo::fs::read_text_file(expected_a);
                ctx.expect(bytes.has_value() && bytes->starts_with("!<arch>\n"),
                           "live static archive has standalone ar/COFF magic header");

                ctx.expect_eq(res->directives.size(), std::size_t{3}, "3 exact directives");
                ctx.expect_eq(res->directives[0], "argo:link-search=native=" + out_dir.string(),
                              "live link-search directive exact");
                ctx.expect_eq(res->directives[1], std::string("argo:link-lib=static=tiny"),
                              "live link-lib directive exact");
                ctx.expect_eq(res->directives[2], "argo:rerun-if-changed=" + src_path.string(),
                              "live rerun-if-changed directive exact");

                // Incremental second run skips recompilation without error.
                auto res2 = live.compile("tiny");
                ctx.expect(res2.has_value(), "incremental live compile re-run succeeds");
            }

#ifdef _WIN32
            // On Windows, also verify live Windows Clang + llvm-lib build produces tiny_clang.lib!
            if (const auto win_clang = argo::toolchain::discover_windows_llvm_tool("clang");
                win_clang.has_value()) {
                const auto win_llvm_lib = argo::toolchain::discover_windows_llvm_tool("llvm-lib");
                const auto clang_out = tmp->path() / "out_clang";
                argo::cc::Build clang_live;
                clang_live.file(src_path)
                    .include(inc_dir)
                    .define("TINY_BIAS", "7")
                    .std_ver("c17")
                    .opt_level(1)
                    .compiler(win_clang->string())
                    .out_dir(clang_out)
                    .emit_stdout(false);
                if (win_llvm_lib) {
                    clang_live.archiver(win_llvm_lib->string());
                }
                auto cres = clang_live.compile("tiny_clang");
                ctx.expect(cres.has_value(),
                           cres ? "live Windows Clang + llvm-lib compile succeeds"
                                : ("live Windows Clang compile failed: " + cres.error()));
                if (cres) {
                    const auto expected_lib = clang_out / "tiny_clang.lib";
                    ctx.expect_eq(cres->artifact_path.string(), expected_lib.string(),
                                  "Windows Clang artifact_path is tiny_clang.lib");
                    ctx.expect(argo::fs::exists(expected_lib).value_or(false),
                               "tiny_clang.lib exists on disk");
                }
            }
#endif

            // Missing source fails cleanly under real NativeProcessRunner.
            argo::cc::Build missing;
            missing.file(tmp->path() / "does_not_exist.c").out_dir(out_dir).emit_stdout(false);
            ctx.expect(!missing.compile("missing").has_value(),
                       "live compile fails cleanly on missing .c file");
        }
    }

    return ctx.summary();
}
