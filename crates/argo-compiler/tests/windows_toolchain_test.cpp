import std;
import argo.test;
import argo.test.support;
import argo.toolchain.test_support;
import argo.fs;
import argo.process;
import argo.process.native;
import argo.toolchain;
import argo.cas;
import argo.toolchain.vs_env;
import argo.toolchain.msvc;
import argo.toolchain.clang_cl;

int main() {
    argo::test::Context ctx;
    using argo::test::FakeProcessRunner;
    using argo::test::has_arg;
    using argo::test::has_arg_pair;
    using argo::test::has_arg_prefix;
    using argo::toolchain::BuildProfile;
    using argo::toolchain::ClangConfig;
    using argo::toolchain::ClangToolchain;
    using argo::toolchain::CompileOptions;
    using argo::toolchain::ModuleMapping;

    auto tmp = argo::test::TempDir::create("windows_toolchain");
    ctx.expect(tmp.has_value(), "TempDir created for windows_toolchain");
    if (!tmp) {
        return ctx.summary();
    }

    const ClangToolchain tc = argo::test::make_fake_clang_toolchain();
    const auto debug_opts = CompileOptions::for_profile(BuildProfile::Debug);
    const auto release_opts = CompileOptions::for_profile(BuildProfile::Release);
    const std::array<ModuleMapping, 1> std_only{ModuleMapping{"std", "/cache/std.pcm"}};

    // 18. Extended Toolchain virtual methods, Windows CRT modes, and Windows ClangToolchain (mocked)
    {
        using argo::toolchain::ClangClConfig;
        using argo::toolchain::ClangClToolchain;
        using argo::toolchain::DepfileFormat;
        using argo::toolchain::MsvcConfig;
        using argo::toolchain::MsvcToolchain;

        // Unix ClangToolchain defaults
        ctx.expect_eq(tc.toolchain_id(), std::string_view("clang"), "Unix Clang toolchain_id");
        ctx.expect_eq(tc.object_extension(), std::string_view(".o"), "Unix Clang object_extension");
        ctx.expect_eq(tc.exe_extension(), std::string_view(""), "Unix Clang exe_extension");
        ctx.expect_eq(tc.static_lib_filename("foo"), std::string("libfoo.a"),
                      "Unix Clang static_lib_filename");
        ctx.expect_eq(tc.import_lib_filename("foo"), std::string(""),
                      "Unix Clang import_lib_filename empty");
        ctx.expect(tc.depfile_format() == DepfileFormat::Makefile,
                   "Unix Clang depfile_format is Makefile");
        ctx.expect(!tc.uses_msvc_flags(), "Unix Clang uses_msvc_flags is false");
        ctx.expect(tc.env_overrides().empty(), "Unix Clang env_overrides empty");

        // Windows MSVC-ABI ClangToolchain
        ClangConfig win_clang_cfg;
        win_clang_cfg.compiler = R"(C:\LLVM\bin\clang++.exe)";
        win_clang_cfg.std_cppm = R"(C:\VS\VC\Tools\MSVC\14.50\modules\std.ixx)";
        win_clang_cfg.linker = "lld";
        win_clang_cfg.msvc_abi = true;
        win_clang_cfg.archiver = R"(C:\LLVM\bin\llvm-lib.exe)";
        win_clang_cfg.env_overrides = {{"INCLUDE", R"(C:\VS\include)"}, {"LIB", R"(C:\VS\lib)"}};
        const ClangToolchain win_clang(win_clang_cfg);

        ctx.expect_eq(win_clang.toolchain_id(), std::string_view("clang"),
                      "Win Clang toolchain_id");
        ctx.expect_eq(win_clang.stdlib_name(), std::string_view("msvc-stl"),
                      "Win Clang stdlib_name is msvc-stl");
        ctx.expect_eq(win_clang.object_extension(), std::string_view(".obj"),
                      "Win Clang object_extension");
        ctx.expect_eq(win_clang.exe_extension(), std::string_view(".exe"),
                      "Win Clang exe_extension");
        ctx.expect_eq(win_clang.static_lib_filename("demo"), std::string("demo.lib"),
                      "Win Clang static_lib_filename");
        ctx.expect_eq(win_clang.shared_lib_filename("demo"), std::string("demo.dll"),
                      "Win Clang shared_lib_filename");
        ctx.expect_eq(win_clang.import_lib_filename("demo"), std::string("demo.lib"),
                      "Win Clang import_lib_filename");
        ctx.expect_eq(win_clang.runtime_lib_env_var(), std::string_view("PATH"),
                      "Win Clang runtime_lib_env_var");
        ctx.expect(!win_clang.uses_msvc_flags(), "Win Clang uses_msvc_flags is false");
        ctx.expect_eq(win_clang.env_overrides().size(), std::size_t{2},
                      "Win Clang exposes env_overrides");

        // CRT linkage mapping and fingerprint invalidation
        auto dbg_static = debug_opts;
        dbg_static.crt = "static";
        auto rel_static = release_opts;
        rel_static.crt = "static";
        ctx.expect(win_clang.fingerprint(dbg_static) != win_clang.fingerprint(debug_opts),
                   "Win Clang fingerprint invalidates on crt=static");
        ctx.expect(win_clang.std_fingerprint(dbg_static) != win_clang.std_fingerprint(debug_opts),
                   "Win Clang std_fingerprint invalidates on crt=static");
        ctx.expect(win_clang.std_fingerprint(rel_static) != win_clang.std_fingerprint(release_opts),
                   "Win Clang Release std_fingerprint invalidates on crt=static");

        auto win_pic_dbg = debug_opts;
        win_pic_dbg.pic = true;
        const auto wsrc =
            win_clang.source_compile_args("src/main.cpp", "obj/main.obj", std_only, win_pic_dbg);
        ctx.expect(!has_arg(wsrc, "-stdlib=libc++"), "Win Clang omits -stdlib=libc++");
        ctx.expect(!has_arg(wsrc, "-fPIC"), "Win Clang omits -fPIC");
        ctx.expect(has_arg(wsrc, "-fms-runtime-lib=dll_dbg"),
                   "Win Clang Debug default emits -fms-runtime-lib=dll_dbg");
        const auto wsrc_static =
            win_clang.source_compile_args("src/main.cpp", "obj/main.obj", std_only, rel_static);
        ctx.expect(has_arg(wsrc_static, "-fms-runtime-lib=static"),
                   "Win Clang Release crt=static emits -fms-runtime-lib=static");

        FakeProcessRunner win_fake;
        const std::vector<std::filesystem::path> wobjs = {"obj/a.obj"};
        ctx.expect(win_clang.link_shared_lib(wobjs, "out/my.dll", release_opts, win_fake)
                       .has_value(),
                   "Win Clang link_shared_lib succeeds");
        ctx.expect(win_clang.archive_static_lib(wobjs, "out/my.lib", win_fake).has_value(),
                   "Win Clang archive_static_lib succeeds");
        ctx.expect_eq(win_fake.recorded.size(), std::size_t{2}, "2 Win Clang link/lib commands");
        if (win_fake.recorded.size() == 2) {
            const auto& dll_cmd = win_fake.recorded[0].args;
            ctx.expect(has_arg(dll_cmd, "-shared"), "Win Clang DLL passes -shared");
            ctx.expect(has_arg(dll_cmd, "-fms-runtime-lib=dll"),
                       "Win Clang DLL link forwards default -fms-runtime-lib=dll");
            ctx.expect(has_arg_prefix(dll_cmd, "-Wl,/IMPLIB:"),
                       "Win Clang DLL passes -Wl,/IMPLIB:");
            ctx.expect(!has_arg_prefix(dll_cmd, "-Wl,-soname"),
                       "Win Clang DLL omits -Wl,-soname");
            ctx.expect(win_fake.recorded[0].env_overrides.contains("LIB"),
                       "Win Clang forwards env_overrides to linker");

            const auto& lib_cmd = win_fake.recorded[1].args;
            ctx.expect_eq(lib_cmd[0], std::string(R"(C:\LLVM\bin\llvm-lib.exe)"),
                          "Win Clang archive uses llvm-lib.exe");
            ctx.expect(has_arg(lib_cmd, "/nologo"), "Win Clang archive passes /nologo");
            ctx.expect(has_arg(lib_cmd, "/OUT:out/my.lib"), "Win Clang archive passes /OUT:");
            ctx.expect(win_fake.recorded[1].env_overrides.contains("INCLUDE"),
                       "Win Clang forwards env_overrides to archiver");
        }

        // Explicit `-fms-runtime-lib=static` in `opts.flags` must pass through
        // `ensure_std_module`, `compile_pcm_to_obj`, `link_executable`, and `link_shared_lib`
        // without being dropped or duplicated by default CRT injection.
        {
            auto explicit_crt_opts = debug_opts;
            explicit_crt_opts.flags = {"-fms-runtime-lib=static"};
            ctx.expect(argo::toolchain::detail::is_pcm_compat_flag("-fms-runtime-lib=static") &&
                           argo::toolchain::detail::is_pcm_codegen_flag("-fms-runtime-lib=static"),
                       "-fms-runtime-lib= recognized as PCM compat + codegen flag");
            ctx.expect(win_clang.std_fingerprint(explicit_crt_opts) !=
                           win_clang.std_fingerprint(debug_opts),
                       "explicit -fms-runtime-lib=static invalidates std_fingerprint");

            FakeProcessRunner crt_fake;
            ctx.expect(
                win_clang.ensure_std_module(tmp->path() / "win_crt_std", explicit_crt_opts, crt_fake)
                    .has_value(),
                "Win Clang ensure_std_module with explicit -fms-runtime-lib=static succeeds");
            ctx.expect(win_clang
                           .compile_pcm_to_obj("pcm/u.pcm", "obj/u.obj", std_only,
                                               explicit_crt_opts, crt_fake)
                           .has_value(),
                       "Win Clang compile_pcm_to_obj with explicit -fms-runtime-lib=static succeeds");
            ctx.expect(win_clang.link_executable(wobjs, "out/app.exe", explicit_crt_opts, crt_fake)
                           .has_value(),
                       "Win Clang link_executable with explicit -fms-runtime-lib=static succeeds");
            ctx.expect(win_clang.link_shared_lib(wobjs, "out/app.dll", explicit_crt_opts, crt_fake)
                           .has_value(),
                       "Win Clang link_shared_lib with explicit -fms-runtime-lib=static succeeds");

            ctx.expect_eq(crt_fake.recorded.size(), std::size_t{4},
                          "4 explicit CRT Win Clang commands recorded");
            if (crt_fake.recorded.size() == 4) {
                for (std::size_t idx = 0; idx < 4; ++idx) {
                    const auto& cmd = crt_fake.recorded[idx].args;
                    ctx.expect(has_arg(cmd, "-fms-runtime-lib=static") &&
                                   !has_arg(cmd, "-fms-runtime-lib=dll_dbg"),
                               std::format("Win Clang cmd[{}] preserves explicit "
                                           "-fms-runtime-lib=static without default dll_dbg",
                                           idx));
                }
            }
        }

        // Mocked MsvcToolchain contract & flags
        MsvcConfig msvc_cfg;
        msvc_cfg.compiler = R"(C:\VS\bin\cl.exe)";
        msvc_cfg.linker = R"(C:\VS\bin\link.exe)";
        msvc_cfg.archiver = R"(C:\VS\bin\lib.exe)";
        msvc_cfg.std_ixx = R"(C:\VS\modules\std.ixx)";
        msvc_cfg.msvc_version = "14.50.35717";
        msvc_cfg.supports_cpp23preview = true;
        msvc_cfg.env_overrides = {{"INCLUDE", R"(C:\VS\include)"}, {"LIB", R"(C:\VS\lib)"}};
        const MsvcToolchain msvc_tc(msvc_cfg);

        ctx.expect_eq(msvc_tc.toolchain_id(), std::string_view("msvc"), "MSVC toolchain_id");
        ctx.expect_eq(msvc_tc.module_extension(), std::string_view(".ifc"),
                      "MSVC module_extension");
        ctx.expect_eq(msvc_tc.object_extension(), std::string_view(".obj"),
                      "MSVC object_extension");
        ctx.expect_eq(msvc_tc.exe_extension(), std::string_view(".exe"), "MSVC exe_extension");
        ctx.expect_eq(msvc_tc.static_lib_filename("m"), std::string("m.lib"),
                      "MSVC static_lib_filename");
        ctx.expect_eq(msvc_tc.shared_lib_filename("m"), std::string("m.dll"),
                      "MSVC shared_lib_filename");
        ctx.expect_eq(msvc_tc.import_lib_filename("m"), std::string("m.lib"),
                      "MSVC import_lib_filename");
        ctx.expect(msvc_tc.depfile_format() == DepfileFormat::MsvcJson,
                   "MSVC depfile_format is MsvcJson");
        ctx.expect_eq(msvc_tc.runtime_lib_env_var(), std::string_view("PATH"),
                      "MSVC runtime_lib_env_var");
        ctx.expect(msvc_tc.uses_msvc_flags(), "MSVC uses_msvc_flags is true");
        ctx.expect_eq(msvc_tc.stdlib_name(), std::string_view("msvc-stl"), "MSVC stdlib_name");

        // Edition mapping on MSVC
        auto ed = debug_opts;
        ed.cxx_standard = "c++14";
        ctx.expect_eq(argo::toolchain::msvc_std_flag(ed, true), std::string("/std:c++14"),
                      "MSVC c++14");
        ed.cxx_standard = "c++17";
        ctx.expect_eq(argo::toolchain::msvc_std_flag(ed, true), std::string("/std:c++17"),
                      "MSVC c++17");
        ed.cxx_standard = "c++20";
        ctx.expect_eq(argo::toolchain::msvc_std_flag(ed, true), std::string("/std:c++20"),
                      "MSVC c++20");
        ed.cxx_standard = "c++23";
        ctx.expect_eq(argo::toolchain::msvc_std_flag(ed, true), std::string("/std:c++23preview"),
                      "MSVC c++23 with preview");
        ctx.expect_eq(argo::toolchain::msvc_std_flag(ed, false), std::string("/std:c++latest"),
                      "MSVC c++23 fallback to /std:c++latest");
        ed.cxx_standard = "c++26";
        ctx.expect_eq(argo::toolchain::msvc_std_flag(ed, true), std::string("/std:c++latest"),
                      "MSVC c++26");

        // CRT fingerprint sensitivity on MSVC
        ctx.expect(msvc_tc.fingerprint(dbg_static) != msvc_tc.fingerprint(debug_opts),
                   "MSVC fingerprint invalidates on crt=static");
        ctx.expect(msvc_tc.std_fingerprint(dbg_static) != msvc_tc.std_fingerprint(debug_opts),
                   "MSVC std_fingerprint invalidates on crt=static");

        // Mocked probe_msvc_cpp23preview (D9002 fallback + caching)
        {
            class MockProbeRunner final : public argo::process::ProcessRunner {
              public:
                std::size_t calls = 0;
                std::string reply;
                [[nodiscard]] std::expected<argo::process::ProcessResult, std::string>
                run(const argo::process::CommandSpec&) override {
                    ++calls;
                    return argo::process::ProcessResult{0, reply};
                }
            };
            argo::toolchain::clear_msvc_probe_cache();
            MockProbeRunner pr;
            pr.reply = "cl : Command line warning D9002 : ignoring unknown option '/std:c++23preview'";
            ctx.expect(!argo::toolchain::probe_msvc_cpp23preview("old-cl.exe", {}, pr),
                       "D9002 warning causes probe_msvc_cpp23preview to return false");
            ctx.expect(!argo::toolchain::probe_msvc_cpp23preview("old-cl.exe", {}, pr),
                       "cached probe returns false");
            ctx.expect_eq(pr.calls, std::size_t{1}, "probe_msvc_cpp23preview cached after 1 call");

            pr.reply.clear();
            ctx.expect(argo::toolchain::probe_msvc_cpp23preview("new-cl.exe", {}, pr),
                       "clean exit 0 causes probe_msvc_cpp23preview to return true");
            argo::toolchain::clear_msvc_probe_cache();
        }

        // Verify MSVC compile, check, C17, archive, link flags + wrapper rules
        auto msvc_opts = release_opts;
        msvc_opts.debug = true;
        msvc_opts.lto = "fat";
        msvc_opts.crt = "static";
        msvc_opts.include_dirs = {"inc"};
        msvc_opts.system_include_dirs = {"ext_inc"};
        msvc_opts.defines = {"FOO=1"};
        msvc_opts.link_dirs = {"lib_dir"};
        msvc_opts.links = {"ws2_32", "static=mylib"};
        msvc_opts.depfile = "obj/main.dep.json";
        msvc_opts.wrapper = "sccache";

        const std::array<ModuleMapping, 1> ifc_deps{ModuleMapping{"std", "cache/std.ifc"}};
        FakeProcessRunner msvc_fake;
        const auto m_obj = tmp->path() / "msvc_mock" / "main.obj";
        const auto c_obj = tmp->path() / "msvc_mock" / "c.obj";
        ctx.expect(msvc_tc.compile_source("src/main.cpp", m_obj, ifc_deps, msvc_opts, msvc_fake)
                       .has_value(),
                   "mock MSVC compile_source succeeds");
        ctx.expect(msvc_tc.check_source("src/main.cpp", ifc_deps, msvc_opts, msvc_fake).has_value(),
                   "mock MSVC check_source succeeds");
        ctx.expect(
            msvc_tc.compile_c_source("src/c.c", c_obj, msvc_opts, msvc_fake, "obj/c.dep.json")
                .has_value(),
            "mock MSVC compile_c_source succeeds");
        const std::vector<std::filesystem::path> mobjs = {m_obj};
        ctx.expect(msvc_tc.archive_static_lib(mobjs, tmp->path() / "msvc_mock" / "a.lib", msvc_fake)
                       .has_value(),
                   "mock MSVC archive_static_lib succeeds");
        ctx.expect(msvc_tc
                       .link_executable(mobjs, tmp->path() / "msvc_mock" / "app.exe", msvc_opts,
                                        msvc_fake)
                       .has_value(),
                   "mock MSVC link_executable succeeds");
        ctx.expect(msvc_tc
                       .link_shared_lib(mobjs, tmp->path() / "msvc_mock" / "mod.dll", msvc_opts,
                                        msvc_fake)
                       .has_value(),
                   "mock MSVC link_shared_lib succeeds");

        ctx.expect_eq(msvc_fake.recorded.size(), std::size_t{6}, "6 mock MSVC commands");
        if (msvc_fake.recorded.size() == 6) {
            const auto& comp = msvc_fake.recorded[0].args;
            ctx.expect_eq(comp[0], std::string("sccache"), "MSVC compile prepends wrapper");
            ctx.expect(has_arg(comp, "/nologo") && has_arg(comp, "/utf-8") &&
                           has_arg(comp, "/EHsc") && has_arg(comp, "/permissive-"),
                       "MSVC baseline flags present");
            ctx.expect(has_arg(comp, "/O2") && has_arg(comp, "/Z7") && has_arg(comp, "/MT") &&
                           has_arg(comp, "/GL"),
                       "MSVC Release+debug+static+LTO emits /O2 /Z7 /MT /GL");
            ctx.expect(has_arg_pair(comp, "/external:I", "ext_inc") &&
                           has_arg(comp, "/external:W0"),
                       "MSVC system_include_dirs emits /external:I and /external:W0");
            ctx.expect(has_arg_pair(comp, "/reference", "std=cache/std.ifc"),
                       "MSVC emits /reference std=cache/std.ifc");
            ctx.expect(has_arg_pair(comp, "/sourceDependencies", "obj/main.dep.json"),
                       "MSVC emits /sourceDependencies");
            ctx.expect(msvc_fake.recorded[0].env_overrides.contains("INCLUDE"),
                       "MSVC forwards env_overrides");

            const auto& chk = msvc_fake.recorded[1].args;
            ctx.expect(has_arg(chk, "/Zs") && !has_arg(chk, "/c") && !has_arg(chk, "/GL"),
                       "MSVC check_source emits /Zs and omits /c /GL");

            const auto& cc = msvc_fake.recorded[2].args;
            ctx.expect(has_arg(cc, "/TC") && has_arg(cc, "/std:c17") && !has_arg(cc, "/EHsc"),
                       "MSVC C17 emits /TC /std:c17 and omits /EHsc");

            const auto& ar = msvc_fake.recorded[3].args;
            ctx.expect_eq(ar[0], std::string(R"(C:\VS\bin\lib.exe)"),
                          "MSVC archive never prepends wrapper");
            ctx.expect(has_arg(ar, "/nologo"), "MSVC lib.exe passes /nologo");

            const auto& exe = msvc_fake.recorded[4].args;
            ctx.expect_eq(exe[0], std::string(R"(C:\VS\bin\link.exe)"),
                          "MSVC link_executable never prepends wrapper");
            ctx.expect(has_arg(exe, "/DEBUG") && has_arg(exe, "/LTCG"),
                       "MSVC link_executable passes /DEBUG and /LTCG");
            ctx.expect(has_arg(exe, "/LIBPATH:lib_dir") && has_arg(exe, "ws2_32.lib") &&
                           has_arg(exe, "mylib.lib"),
                       "MSVC link_executable translates link_dirs and links to /LIBPATH and .lib");

            const auto dll = msvc_fake.recorded[5].args;
            ctx.expect(has_arg(dll, "/DLL") && has_arg_prefix(dll, "/IMPLIB:"),
                       "MSVC link_shared_lib passes /DLL and /IMPLIB:");
        }

        // Issue #20, #24, #25 mocked unit checks on MsvcToolchain, ClangClToolchain, Win Clang
        {
            // #20: MSVC std_fingerprint normalization (O2 == O3, dedup/reorder, unconditional strip)
            auto m_o2 = release_opts;
            m_o2.opt_level = 2;
            auto m_o3 = release_opts;
            m_o3.opt_level = 3;
            ctx.expect_eq(msvc_tc.std_fingerprint(m_o2), msvc_tc.std_fingerprint(m_o3),
                          "MSVC std_fingerprint treats O2 and O3 identically (/O2)");

            auto m_redundant = m_o2;
            m_redundant.lto = "thin";
            m_redundant.flags = {"/permissive-", "/EHsc", "/nologo", "/utf-8", "/MD", "/GL",
                                 "/fp:fast", "/arch:AVX2", "/fp:fast", "-D_CRT_SECURE_NO_WARNINGS"};
            auto m_clean = m_o3;
            m_clean.lto = "fat";
            m_clean.defines = {"_CRT_SECURE_NO_WARNINGS"};
            m_clean.flags = {"/arch:AVX2", "/fp:fast"};
            ctx.expect_eq(msvc_tc.std_fingerprint(m_redundant), msvc_tc.std_fingerprint(m_clean),
                          "MSVC std_fingerprint strips unconditional/duplicate flags and sorts");

            // #20: Failed MSVC ensure_std_module removes empty out_dir
            FakeProcessRunner m_fail_fake;
            m_fail_fake.next_exit_code = 1;
            const auto m_fail_dir = tmp->path() / "failed_msvc_std";
            ctx.expect(!msvc_tc.ensure_std_module(m_fail_dir, debug_opts, m_fail_fake).has_value(),
                       "failing MSVC ensure_std_module returns error");
            ctx.expect(!argo::fs::exists(m_fail_dir).value_or(true),
                       "failing MSVC ensure_std_module cleans up empty out_dir");

            // #24.3: MSVC LTO thin -> /LTCG:incremental, fat -> /LTCG
            FakeProcessRunner lto_msvc_fake;
            auto thin_m = release_opts;
            thin_m.lto = "thin";
            auto fat_m = release_opts;
            fat_m.lto = "fat";
            ctx.expect(msvc_tc
                           .link_executable(mobjs, tmp->path() / "msvc_lto" / "thin.exe", thin_m,
                                            lto_msvc_fake)
                           .has_value(),
                       "MSVC thin LTO link_executable succeeds");
            ctx.expect(msvc_tc
                           .link_shared_lib(mobjs, tmp->path() / "msvc_lto" / "thin.dll", thin_m,
                                            lto_msvc_fake)
                           .has_value(),
                       "MSVC thin LTO link_shared_lib succeeds");
            ctx.expect(msvc_tc
                           .link_executable(mobjs, tmp->path() / "msvc_lto" / "fat.exe", fat_m,
                                            lto_msvc_fake)
                           .has_value(),
                       "MSVC fat LTO link_executable succeeds");
            if (lto_msvc_fake.recorded.size() == 3) {
                ctx.expect(has_arg(lto_msvc_fake.recorded[0].args, "/LTCG:incremental") &&
                               !has_arg(lto_msvc_fake.recorded[0].args, "/LTCG"),
                           "MSVC thin LTO exe emits /LTCG:incremental");
                ctx.expect(has_arg(lto_msvc_fake.recorded[1].args, "/LTCG:incremental") &&
                               !has_arg(lto_msvc_fake.recorded[1].args, "/LTCG"),
                           "MSVC thin LTO dll emits /LTCG:incremental");
                ctx.expect(has_arg(lto_msvc_fake.recorded[2].args, "/LTCG") &&
                               !has_arg(lto_msvc_fake.recorded[2].args, "/LTCG:incremental"),
                           "MSVC fat LTO exe emits /LTCG");
            }

            // #25: MSVC native PGO fingerprint + /GL + /GENPROFILE + /PGD + /USEPROFILE:PGD=
            auto pgo_gen = release_opts;
            pgo_gen.pgo_generate = true;
            pgo_gen.lto = "thin"; // PGO must replace /LTCG:incremental and avoid duplicate /GL
            auto pgo_use = release_opts;
            pgo_use.pgo_use = tmp->path() / "msvc_pgo_unit" / "app.pgd";
            ctx.expect(argo::fs::create_directories(pgo_use.pgo_use.parent_path()).has_value(),
                       "create msvc_pgo_unit dir");
            ctx.expect(argo::fs::write_text_file(pgo_use.pgo_use, "PGD_V1").has_value(),
                       "write unit app.pgd v1");

            const auto fp_base = msvc_tc.fingerprint(release_opts);
            const auto fp_gen = msvc_tc.fingerprint(pgo_gen);
            const auto fp_use1 = msvc_tc.fingerprint(pgo_use);
            ctx.expect(fp_gen != fp_base && fp_use1 != fp_base && fp_gen != fp_use1,
                       "MSVC fingerprint distinguishes base, pgo_generate, and pgo_use");
            ctx.expect(argo::fs::write_text_file(pgo_use.pgo_use, "PGD_V2").has_value(),
                       "overwrite unit app.pgd v2");
            ctx.expect(msvc_tc.fingerprint(pgo_use) != fp_use1,
                       "MSVC fingerprint invalidates when .pgd contents change");

            const auto pgo_src_args =
                msvc_tc.source_compile_args("src/main.cpp", "obj/main.obj", {}, pgo_gen);
            ctx.expect_eq(std::ranges::count(pgo_src_args, std::string("/GL")), std::ptrdiff_t{1},
                          "MSVC pgo_generate + lto emits exactly one /GL");

            FakeProcessRunner pgo_msvc_fake;
            const auto pgo_exe = tmp->path() / "msvc_pgo_unit" / "bench.exe";
            const auto pgo_dll = tmp->path() / "msvc_pgo_unit" / "bench.dll";
            ctx.expect(msvc_tc.link_executable(mobjs, pgo_exe, pgo_gen, pgo_msvc_fake).has_value(),
                       "MSVC pgo_generate link_executable succeeds");
            ctx.expect(msvc_tc.link_shared_lib(mobjs, pgo_dll, pgo_gen, pgo_msvc_fake).has_value(),
                       "MSVC pgo_generate link_shared_lib succeeds");
            ctx.expect(msvc_tc.link_executable(mobjs, pgo_exe, pgo_use, pgo_msvc_fake).has_value(),
                       "MSVC pgo_use link_executable succeeds");
            ctx.expect(msvc_tc.link_shared_lib(mobjs, pgo_dll, pgo_use, pgo_msvc_fake).has_value(),
                       "MSVC pgo_use link_shared_lib succeeds");
            if (pgo_msvc_fake.recorded.size() == 4) {
                const auto exp_exe_pgd = (tmp->path() / "msvc_pgo_unit" / "bench.pgd").string();
                ctx.expect(has_arg(pgo_msvc_fake.recorded[0].args, "/LTCG") &&
                               has_arg(pgo_msvc_fake.recorded[0].args, "/GENPROFILE") &&
                               has_arg(pgo_msvc_fake.recorded[0].args, "/PGD:" + exp_exe_pgd) &&
                               !has_arg(pgo_msvc_fake.recorded[0].args, "/LTCG:incremental"),
                           "MSVC pgo_generate exe emits /LTCG /GENPROFILE /PGD: (no /LTCG:incremental)");
                ctx.expect(has_arg(pgo_msvc_fake.recorded[1].args, "/LTCG") &&
                               has_arg(pgo_msvc_fake.recorded[1].args, "/GENPROFILE") &&
                               has_arg_prefix(pgo_msvc_fake.recorded[1].args, "/PGD:") &&
                               !has_arg(pgo_msvc_fake.recorded[1].args, "/LTCG:incremental"),
                           "MSVC pgo_generate dll emits /LTCG /GENPROFILE /PGD:");
                ctx.expect(has_arg(pgo_msvc_fake.recorded[2].args, "/LTCG") &&
                               has_arg(pgo_msvc_fake.recorded[2].args,
                                       "/USEPROFILE:PGD=" + pgo_use.pgo_use.string()) &&
                               !has_arg(pgo_msvc_fake.recorded[2].args, "/LTCG:incremental"),
                           "MSVC pgo_use exe emits /LTCG /USEPROFILE:PGD= (no /LTCG:incremental)");
                ctx.expect(has_arg(pgo_msvc_fake.recorded[3].args, "/LTCG") &&
                               has_arg(pgo_msvc_fake.recorded[3].args,
                                       "/USEPROFILE:PGD=" + pgo_use.pgo_use.string()),
                           "MSVC pgo_use dll emits /LTCG /USEPROFILE:PGD=");
            }
        }

        // Mocked ClangClToolchain contract & flags
        ClangClConfig ccl_cfg;
        ccl_cfg.compiler = R"(C:\LLVM\bin\clang-cl.exe)";
        ccl_cfg.linker = R"(C:\LLVM\bin\lld-link.exe)";
        ccl_cfg.archiver = R"(C:\LLVM\bin\llvm-lib.exe)";
        ccl_cfg.std_ixx = R"(C:\VS\modules\std.ixx)";
        ccl_cfg.env_overrides = {{"INCLUDE", R"(C:\VS\include)"}, {"LIB", R"(C:\VS\lib)"}};
        const ClangClToolchain ccl_tc(ccl_cfg);

        ctx.expect_eq(ccl_tc.toolchain_id(), std::string_view("clang-cl"),
                      "clang-cl toolchain_id");
        ctx.expect_eq(ccl_tc.module_extension(), std::string_view(".pcm"),
                      "clang-cl module_extension");
        ctx.expect_eq(ccl_tc.object_extension(), std::string_view(".obj"),
                      "clang-cl object_extension");
        ctx.expect(ccl_tc.depfile_format() == DepfileFormat::Makefile,
                   "clang-cl depfile_format is Makefile");
        ctx.expect(ccl_tc.uses_msvc_flags(), "clang-cl uses_msvc_flags is true");

        const auto ccl_src =
            ccl_tc.source_compile_args("src/main.cpp", "obj/main.obj", std_only, debug_opts);
        ctx.expect(has_arg(ccl_src, "/std:c++23preview") && has_arg(ccl_src, "/MDd") &&
                       has_arg(ccl_src, "/Z7"),
                   "clang-cl source args emit MSVC flags");
        ctx.expect(has_arg_pair(ccl_src, "-Xclang", "-fmodule-file=std=/cache/std.pcm"),
                   "clang-cl forwards module mappings via -Xclang -fmodule-file=");

        const auto ccl_mod =
            ccl_tc.module_compile_args("src/a.cppm", "pcm/a.pcm", std_only, debug_opts);
        ctx.expect(has_arg(ccl_mod, "/clang:--precompile") &&
                       has_arg(ccl_mod, "/clang:-x") &&
                       has_arg(ccl_mod, "/clang:c++-module"),
                   "clang-cl module_compile_args passes /clang:--precompile and c++-module");

        // #24.4 & #24.3 & #20 on clang-cl and Windows Clang
        {
            auto ccl_o2 = release_opts;
            ccl_o2.opt_level = 2;
            auto ccl_o3 = release_opts;
            ccl_o3.opt_level = 3;
            const auto args_o2 =
                ccl_tc.source_compile_args("src/a.cpp", "obj/a.obj", std_only, ccl_o2);
            const auto args_o3 =
                ccl_tc.source_compile_args("src/a.cpp", "obj/a.obj", std_only, ccl_o3);
            ctx.expect(has_arg(args_o2, "/O2") && !has_arg(args_o2, "/clang:-O3"),
                       "clang-cl opt_level=2 emits /O2 without /clang:-O3");
            ctx.expect(has_arg(args_o3, "/O2") && has_arg(args_o3, "/clang:-O3"),
                       "clang-cl opt_level=3 emits /O2 + /clang:-O3");
            ctx.expect(ccl_tc.std_fingerprint(ccl_o2) != ccl_tc.std_fingerprint(ccl_o3),
                       "clang-cl std_fingerprint distinguishes opt_level=2 from opt_level=3");

            auto ccl_norm_a = ccl_o3;
            ccl_norm_a.flags = {"/permissive-", "/EHsc", "/nologo", "/utf-8", "/MD",
                                "/arch:AVX2", "/fp:fast", "/fp:fast"};
            auto ccl_norm_b = ccl_o3;
            ccl_norm_b.flags = {"/fp:fast", "/arch:AVX2"};
            ctx.expect_eq(ccl_tc.std_fingerprint(ccl_norm_a), ccl_tc.std_fingerprint(ccl_norm_b),
                          "clang-cl std_fingerprint strips unconditional/duplicate flags and sorts");

            // Failed clang-cl ensure_std_module removes empty out_dir
            FakeProcessRunner ccl_fail_fake;
            ccl_fail_fake.next_exit_code = 1;
            const auto ccl_fail_dir = tmp->path() / "failed_ccl_std";
            ctx.expect(!ccl_tc.ensure_std_module(ccl_fail_dir, debug_opts, ccl_fail_fake).has_value(),
                       "failing clang-cl ensure_std_module returns error");
            ctx.expect(!argo::fs::exists(ccl_fail_dir).value_or(true),
                       "failing clang-cl ensure_std_module cleans up empty out_dir");

            // ThinLTO incremental cache on clang-cl & Windows Clang
            auto thin_opts = release_opts;
            thin_opts.lto = "thin";
            auto thin_custom = thin_opts;
            thin_custom.lto_cache_dir = tmp->path() / "custom_thinlto_cache";

            FakeProcessRunner thin_fake;
            const auto ccl_thin_exe = tmp->path() / "ccl_thin" / "app.exe";
            const auto ccl_thin_dll = tmp->path() / "ccl_thin" / "app.dll";
            ctx.expect(ccl_tc.link_executable(wobjs, ccl_thin_exe, thin_opts, thin_fake).has_value(),
                       "clang-cl thin LTO link_executable (default cache) succeeds");
            ctx.expect(ccl_tc.link_shared_lib(wobjs, ccl_thin_dll, thin_custom, thin_fake).has_value(),
                       "clang-cl thin LTO link_shared_lib (custom cache) succeeds");
            ctx.expect(win_clang.link_executable(wobjs, "out/app.exe", thin_custom, thin_fake)
                           .has_value(),
                       "Win Clang thin LTO link_executable succeeds");
            ctx.expect(win_clang.link_shared_lib(wobjs, "out/app.dll", thin_custom, thin_fake)
                           .has_value(),
                       "Win Clang thin LTO link_shared_lib succeeds");
            if (thin_fake.recorded.size() == 4) {
                const auto def_dir =
                    (ccl_thin_exe.parent_path() / "deps" / "lto-cache").string();
                const auto cust_dir = thin_custom.lto_cache_dir.string();
                ctx.expect(has_arg(thin_fake.recorded[0].args, "/lldltocache:" + def_dir),
                           "clang-cl thin LTO exe emits default /lldltocache:");
                ctx.expect(has_arg(thin_fake.recorded[1].args, "/lldltocache:" + cust_dir),
                           "clang-cl thin LTO dll emits custom /lldltocache:");
                ctx.expect(has_arg(thin_fake.recorded[2].args, "-Wl,/lldltocache:" + cust_dir),
                           "Win Clang thin LTO exe emits -Wl,/lldltocache:");
                ctx.expect(has_arg(thin_fake.recorded[3].args, "-Wl,/lldltocache:" + cust_dir),
                           "Win Clang thin LTO dll emits -Wl,/lldltocache:");
                ctx.expect(argo::fs::exists(thin_custom.lto_cache_dir).value_or(false),
                           "resolve_thinlto_cache_dir created custom cache dir");
            }
        }

        // Issue #14: Sanitizer linking and BMI/CRT compatibility on clang-cl & Windows clang
        {
            ctx.expect(argo::toolchain::detail::is_pcm_compat_flag("-ftrivial-auto-var-init=pattern"),
                       "-ftrivial-auto-var-init=pattern recognized as PCM compat flag");
            ctx.expect(argo::toolchain::detail::is_msvc_bmi_compat_define("_DISABLE_STL_ANNOTATION"),
                       "_DISABLE_STL_ANNOTATION recognized as MSVC BMI compat define");

            auto san_ccl_opts = debug_opts;
            san_ccl_opts.flags = {
                "/MD",
                "-fsanitize=address,undefined",
                "-ftrivial-auto-var-init=pattern",
            };
            san_ccl_opts.defines = {"_DISABLE_STL_ANNOTATION"};
            san_ccl_opts.link_dirs = {"extra_lib_dir"};
            san_ccl_opts.links = {"ws2_32"};
            ctx.expect(ccl_tc.std_fingerprint(san_ccl_opts) != ccl_tc.std_fingerprint(debug_opts),
                       "clang-cl ASan + /MD + _DISABLE_STL_ANNOTATION invalidates std_fingerprint");

            FakeProcessRunner ccl_san_fake;
            ctx.expect(ccl_tc
                           .ensure_std_module(tmp->path() / "ccl_san_std", san_ccl_opts,
                                              ccl_san_fake)
                           .has_value(),
                       "mock clang-cl ensure_std_module with ASan succeeds");
            ctx.expect(ccl_tc
                           .link_executable(wobjs, tmp->path() / "ccl_san" / "app.exe",
                                            san_ccl_opts, ccl_san_fake)
                           .has_value(),
                       "mock clang-cl sanitizer link_executable succeeds");
            ctx.expect(ccl_tc
                           .link_shared_lib(wobjs, tmp->path() / "ccl_san" / "mod.dll",
                                            san_ccl_opts, ccl_san_fake)
                           .has_value(),
                       "mock clang-cl sanitizer link_shared_lib succeeds");
            ctx.expect(ccl_tc
                           .link_executable(wobjs, tmp->path() / "ccl_plain" / "app.exe",
                                            debug_opts, ccl_san_fake)
                           .has_value(),
                       "mock clang-cl non-sanitizer link_executable succeeds");

            ctx.expect_eq(ccl_san_fake.recorded.size(), std::size_t{4},
                          "4 mock clang-cl sanitizer commands recorded");
            if (ccl_san_fake.recorded.size() == 4) {
                const auto& std_cmd = ccl_san_fake.recorded[0].args;
                ctx.expect(has_arg(std_cmd, "/MD") && !has_arg(std_cmd, "/MDd"),
                           "clang-cl std.ixx uses /MD without /MDd");
                ctx.expect(has_arg(std_cmd, "-fsanitize=address,undefined") &&
                               has_arg(std_cmd, "-ftrivial-auto-var-init=pattern") &&
                               has_arg(std_cmd, "/D_DISABLE_STL_ANNOTATION"),
                           "clang-cl std.ixx forwards sanitizer, trivial-auto-var-init, and "
                           "_DISABLE_STL_ANNOTATION");

                const auto& san_exe = ccl_san_fake.recorded[1].args;
                ctx.expect_eq(san_exe[0], std::string(R"(C:\LLVM\bin\clang-cl.exe)"),
                              "clang-cl sanitizer link_executable delegates through clang-cl.exe");
                ctx.expect(has_arg(san_exe, "-fuse-ld=lld") && has_arg(san_exe, "/MD") &&
                               !has_arg(san_exe, "/MDd") &&
                               has_arg(san_exe, "-fsanitize=address,undefined") &&
                               has_arg(san_exe, "/link") && has_arg(san_exe, "/DEBUG") &&
                               has_arg(san_exe, "/LIBPATH:extra_lib_dir") &&
                               has_arg(san_exe, "ws2_32.lib"),
                           "clang-cl sanitizer link_executable forwards driver + /link flags");

                const auto& san_dll = ccl_san_fake.recorded[2].args;
                ctx.expect_eq(san_dll[0], std::string(R"(C:\LLVM\bin\clang-cl.exe)"),
                              "clang-cl sanitizer link_shared_lib delegates through clang-cl.exe");
                ctx.expect(has_arg(san_dll, "/LD") && has_arg(san_dll, "-fuse-ld=lld") &&
                               has_arg(san_dll, "/MD") &&
                               has_arg(san_dll, "-fsanitize=address,undefined") &&
                               has_arg(san_dll, "/link") && has_arg_prefix(san_dll, "/IMPLIB:"),
                           "clang-cl sanitizer link_shared_lib forwards /LD, -fuse-ld=lld, /IMPLIB:");

                const auto& plain_exe = ccl_san_fake.recorded[3].args;
                ctx.expect_eq(plain_exe[0], std::string(R"(C:\LLVM\bin\lld-link.exe)"),
                              "clang-cl non-sanitizer link_executable keeps direct lld-link.exe");
            }

            // Windows Clang (clang++.exe MSVC ABI) sanitizer dynamic CRT linking
            auto san_wcl_opts = debug_opts;
            san_wcl_opts.flags = {
                "-fms-runtime-lib=dll",
                "-fsanitize=address,undefined",
                "-ftrivial-auto-var-init=pattern",
            };
            san_wcl_opts.defines = {"_DISABLE_STL_ANNOTATION"};
            auto san_wcl_static_opts = debug_opts;
            san_wcl_static_opts.flags = {
                "-fms-runtime-lib=static",
                "-fsanitize=address,undefined",
            };
            FakeProcessRunner wcl_san_fake;
            ctx.expect(win_clang.link_executable(wobjs, "out/san.exe", san_wcl_opts, wcl_san_fake)
                           .has_value(),
                       "Win Clang dynamic CRT sanitizer link_executable succeeds");
            ctx.expect(win_clang.link_shared_lib(wobjs, "out/san.dll", san_wcl_opts, wcl_san_fake)
                           .has_value(),
                       "Win Clang dynamic CRT sanitizer link_shared_lib succeeds");
            ctx.expect(
                win_clang.link_executable(wobjs, "out/san_st.exe", san_wcl_static_opts, wcl_san_fake)
                    .has_value(),
                "Win Clang static CRT sanitizer link_executable succeeds");
            ctx.expect_eq(wcl_san_fake.recorded.size(), std::size_t{3},
                          "3 Win Clang sanitizer link commands recorded");
            if (wcl_san_fake.recorded.size() == 3) {
                for (std::size_t idx = 0; idx < 2; ++idx) {
                    const auto& cmd = wcl_san_fake.recorded[idx].args;
                    ctx.expect(has_arg(cmd, "-fms-runtime-lib=dll") &&
                                   has_arg(cmd, "-D_DLL") &&
                                   has_arg(cmd, "-Wl,/NODEFAULTLIB:libcmt"),
                               std::format("Win Clang sanitizer dynamic CRT cmd[{}] passes "
                                           "-D_DLL and -Wl,/NODEFAULTLIB:libcmt",
                                           idx));
                }
                const auto& st_cmd = wcl_san_fake.recorded[2].args;
                ctx.expect(has_arg(st_cmd, "-fms-runtime-lib=static") &&
                               !has_arg(st_cmd, "-D_DLL") &&
                               !has_arg(st_cmd, "-Wl,/NODEFAULTLIB:libcmt"),
                           "Win Clang sanitizer static CRT omits -D_DLL and /NODEFAULTLIB:libcmt");
            }
        }
    }

    // 19. UTF-8 @rsp response-file spilling + vs_env parser & snapshot cache unit tests
    {
        using argo::toolchain::detail::ResponseFileSyntax;

        // 19a. format_response_file Windows vs GNU quoting
        const std::vector<std::string> sample_args = {
            "/nologo",
            R"(/IC:\Program Files\My SDK\include)",
            R"(/DFOO="bar baz")",
            R"(C:\work\dir with spaces\main.cpp)",
        };
        const std::string win_rsp =
            argo::toolchain::detail::format_response_file(sample_args, ResponseFileSyntax::Windows);
        ctx.expect(win_rsp.find(R"("/IC:\Program Files\My SDK\include")") != std::string::npos,
                   "Windows @rsp preserves literal backslashes and quotes spaces");
        ctx.expect(win_rsp.find('\n') == std::string::npos,
                   "Windows @rsp is space-separated so two-token MSVC switches work");

        const std::string gnu_rsp =
            argo::toolchain::detail::format_response_file(sample_args, ResponseFileSyntax::Gnu);
        ctx.expect(gnu_rsp.find(R"("\\Program Files\\My SDK\\include")") != std::string::npos ||
                       gnu_rsp.find(R"(C:\\Program Files\\My SDK\\include)") != std::string::npos,
                   "GNU @rsp escapes backslashes for clang++ driver");

        // 19b. maybe_spill_to_response_file: below vs above threshold & RAII cleanup
        std::vector<std::string> short_cmd = {"cl.exe", "/nologo", "a.cpp"};
        const auto no_spill = argo::toolchain::detail::maybe_spill_to_response_file(
            short_cmd, ResponseFileSyntax::Windows, 8192, 1, tmp->path() / "rsp_dir");
        ctx.expect(no_spill.has_value() && !no_spill->second.active() &&
                       no_spill->first.size() == 3,
                   "short command does not spill to @rsp");

        std::vector<std::string> long_cmd = {"sccache", "cl.exe", "/nologo"};
        for (int i = 0; i < 400; ++i) {
            long_cmd.push_back(std::format("/DVERY_LONG_DEFINE_SYMBOL_{}=1234567890", i));
        }
        ctx.expect(argo::toolchain::detail::estimate_command_line_length(long_cmd) > 8192,
                   "long_cmd exceeds 8192-byte @rsp threshold");

        std::filesystem::path created_rsp_path;
        {
            const auto spilled = argo::toolchain::detail::maybe_spill_to_response_file(
                long_cmd, ResponseFileSyntax::Windows, 8192, /*preserve_prefix=*/2,
                tmp->path() / "rsp_dir");
            ctx.expect(spilled.has_value() && spilled->second.active(),
                       "long command spills to @rsp");
            if (spilled) {
                created_rsp_path = spilled->second.path();
                ctx.expect_eq(spilled->first.size(), std::size_t{3},
                              "preserve_prefix=2 yields [wrapper, compiler, @rsp]");
                ctx.expect_eq(spilled->first[0], std::string("sccache"),
                              "spilled preserves wrapper argv[0]");
                ctx.expect_eq(spilled->first[1], std::string("cl.exe"),
                              "spilled preserves compiler argv[1]");
                ctx.expect(spilled->first[2].starts_with("@"), "spilled argv[2] is @<rsp_path>");
                const auto rsp_txt = argo::fs::read_text_file(created_rsp_path);
                ctx.expect(rsp_txt.has_value() &&
                               rsp_txt->find("/DVERY_LONG_DEFINE_SYMBOL_399=1234567890") !=
                                   std::string::npos,
                           "spilled .rsp contains tail arguments");
            }
        }
        // ScopedResponseFile RAII guard deleted the .rsp file on scope exit
        const auto rsp_after = argo::fs::exists(created_rsp_path);
        ctx.expect(rsp_after.has_value() && !*rsp_after,
                   "ScopedResponseFile RAII guard removes .rsp file on scope exit");

        // 19c. run_checked spills automatically when >8192 bytes and allow_rsp_spill == true
        {
            FakeProcessRunner rsp_fake;
            const auto rc = argo::toolchain::detail::run_checked(
                rsp_fake, long_cmd, "test spill", {}, /*allow_rsp_spill=*/true,
                ResponseFileSyntax::Windows, /*preserve_prefix=*/2);
            ctx.expect(rc.has_value(), "run_checked with @rsp spill succeeds");
            ctx.expect_eq(rsp_fake.recorded.size(), std::size_t{1}, "1 spilled run recorded");
            if (rsp_fake.recorded.size() == 1) {
                const auto& ran = rsp_fake.recorded[0].args;
                ctx.expect_eq(ran.size(), std::size_t{3}, "run_checked invoked 3-arg @rsp command");
                if (ran.size() == 3) {
                    ctx.expect(ran[2].starts_with("@"), "run_checked passed @<rsp>");
                    const auto leftover = argo::fs::exists(std::filesystem::path(ran[2].substr(1)));
                    ctx.expect(leftover.has_value() && !*leftover,
                               "run_checked cleaned up .rsp file after execution");
                }
            }
        }

        // 19d. vs_env parsers & snapshot cache round-trip
        {
            const std::string vswhere_json =
                "\xEF\xBB\xBF[{\"installationPath\": \"C:\\\\Program Files\\\\VS\\\\18\\\\Community\"}]";
            const auto inst = argo::toolchain::parse_vswhere_install_path(vswhere_json);
            ctx.expect(inst.has_value() &&
                           inst->string() == R"(C:\Program Files\VS\18\Community)",
                       "parse_vswhere_install_path handles UTF-8 BOM and installationPath");
            ctx.expect(!argo::toolchain::parse_vswhere_install_path("[]").has_value(),
                       "parse_vswhere_install_path rejects empty array");

            const std::string set_out =
                "=C:=C:\\work\r\n"
                "Path=C:\\VS\\bin;C:\\Windows\\System32\r\n"
                "Include=C:\\VS\\include;C:\\SDK\\ucrt\r\n"
                "Lib=C:\\VS\\lib\\x64\r\n"
                "VCToolsInstallDir=C:\\VS\\VC\\Tools\\MSVC\\14.50\\\r\n"
                "WindowsSdkDir=C:\\SDK\\\r\n"
                "UNRELATED_VAR=ignore_me\r\n";
            const auto parsed_env = argo::toolchain::parse_windows_set_output(set_out);
            ctx.expect(parsed_env.contains("PATH") && parsed_env.contains("INCLUDE") &&
                           parsed_env.contains("LIB") &&
                           parsed_env.contains("VCToolsInstallDir") &&
                           parsed_env.contains("WindowsSdkDir"),
                       "parse_windows_set_output captures canonical VS/SDK keys");
            ctx.expect(!parsed_env.contains("UNRELATED_VAR"),
                       "parse_windows_set_output ignores unrelated environment vars");

            const auto k1 = argo::toolchain::compute_vs_env_cache_key(
                R"(C:\VS\18)", "14.50.35717", "amd64", argo::fs::FileMeta{1000, 2048});
            const auto k2 = argo::toolchain::compute_vs_env_cache_key(
                R"(C:\VS\18)", "14.50.35717", "amd64", argo::fs::FileMeta{2000, 2048});
            ctx.expect_eq(k1.size(), std::size_t{16}, "vs_env cache key is 16 hex chars");
            ctx.expect(k1 != k2, "vs_env cache key invalidates when cl.exe mtime changes");

            argo::toolchain::VsEnv sample_env;
            sample_env.cl_exe = R"(C:\VS\cl.exe)";
            sample_env.link_exe = R"(C:\VS\link.exe)";
            sample_env.lib_exe = R"(C:\VS\lib.exe)";
            sample_env.pgomgr_exe = R"(C:\VS\pgomgr.exe)";
            sample_env.std_ixx = R"(C:\VS\modules\std.ixx)";
            sample_env.install_dir = R"(C:\VS)";
            sample_env.msvc_version = "14.50.35717";
            sample_env.env_overrides = parsed_env;
            sample_env.supports_cpp23preview = true;
            sample_env.arch = "amd64";
            sample_env.cl_mtime_ns = 123456789;
            sample_env.cl_size = 65536;

            const auto cache_file = tmp->path() / "vs_cache" / (k1 + ".json");
            ctx.expect(argo::toolchain::save_vs_env_cache(cache_file, sample_env).has_value(),
                       "save_vs_env_cache writes snapshot JSON atomically");
            const auto loaded = argo::toolchain::load_vs_env_cache(cache_file);
            ctx.expect(loaded.has_value(), "load_vs_env_cache reloads snapshot JSON");
            if (loaded) {
                ctx.expect_eq(loaded->cl_exe.string(), sample_env.cl_exe.string(),
                              "cached cl_exe matches");
                ctx.expect_eq(loaded->pgomgr_exe.string(), sample_env.pgomgr_exe.string(),
                              "cached pgomgr_exe matches");
                ctx.expect(loaded->supports_cpp23preview.has_value() &&
                               *loaded->supports_cpp23preview,
                           "cached supports_cpp23preview round-trips cleanly");
                ctx.expect_eq(loaded->arch, std::string("amd64"), "cached arch matches");
                ctx.expect_eq(loaded->cl_mtime_ns, std::int64_t{123456789},
                              "cached cl_mtime_ns matches");
                ctx.expect_eq(loaded->cl_size, std::uintmax_t{65536}, "cached cl_size matches");
                ctx.expect_eq(loaded->std_ixx.string(), sample_env.std_ixx.string(),
                              "cached std_ixx matches");
                ctx.expect_eq(loaded->msvc_version, sample_env.msvc_version,
                              "cached msvc_version matches");
                ctx.expect(loaded->env_overrides == sample_env.env_overrides,
                           "cached env_overrides round-trip cleanly");
            }

            // MsvcToolchain::ensure_std_module hits pre-seeded std.ifc + std.obj cache (0 cmds)
            const auto ifc_cache_dir = tmp->path() / "ifc_std_cache";
            argo::toolchain::MsvcConfig seed_cfg;
            seed_cfg.std_ixx = R"(C:\VS\modules\std.ixx)";
            seed_cfg.msvc_version = "14.50.35717";
            const argo::toolchain::MsvcToolchain seed_msvc(seed_cfg);
            ctx.expect(argo::fs::create_directories(ifc_cache_dir).has_value(),
                       "create ifc std cache dir");
            ctx.expect(argo::fs::write_text_file(ifc_cache_dir / "std.ifc", "FAKE_IFC").has_value(),
                       "seed std.ifc");
            ctx.expect(argo::fs::write_text_file(ifc_cache_dir / "std.obj", "FAKE_OBJ").has_value(),
                       "seed std.obj");
            ctx.expect(argo::fs::write_text_file(ifc_cache_dir / ".fingerprint",
                                                 seed_msvc.std_fingerprint(debug_opts))
                           .has_value(),
                       "seed matching MSVC .fingerprint");
            FakeProcessRunner hit_fake;
            const auto hit_res = seed_msvc.ensure_std_module(ifc_cache_dir, debug_opts, hit_fake);
            ctx.expect(hit_res.has_value() && hit_fake.recorded.empty(),
                       "seeded std.ifc + std.obj cache hit runs 0 commands");
        }
    }

#ifdef _WIN32
    // 20. Live Windows VS 18 multi-toolchain E2E: vs_env discovery + disk cache,
    //     MsvcToolchain, Windows ClangToolchain, and ClangClToolchain
    {
        using argo::toolchain::ClangClToolchain;
        using argo::toolchain::MsvcToolchain;

        argo::process::NativeProcessRunner live_runner;

        // 20a. Live vs_env discovery: fast path + forced cold fallback + disk cache hit
        {
            const auto fast_vs = argo::toolchain::discover_vs_env(live_runner);
            ctx.expect(fast_vs.has_value(), "live discover_vs_env succeeds on VS 18");
            if (fast_vs) {
                ctx.expect(argo::fs::exists(fast_vs->cl_exe).value_or(false),
                           "live vs_env cl_exe exists");
                ctx.expect(argo::fs::exists(fast_vs->link_exe).value_or(false),
                           "live vs_env link_exe exists");
                ctx.expect(argo::fs::exists(fast_vs->lib_exe).value_or(false),
                           "live vs_env lib_exe exists");
                ctx.expect(argo::fs::exists(fast_vs->std_ixx).value_or(false),
                           "live vs_env std_ixx exists");
            }

            const auto count_cmd_calls = [](const argo::test::RecordingNativeRunner& r) {
                return static_cast<std::size_t>(std::ranges::count_if(
                    r.recorded, [](const argo::process::CommandSpec& spec) {
                        return !spec.args.empty() && spec.args[0] == "cmd.exe";
                    }));
            };

            const auto vs_cache_dir = tmp->path() / "live_vs_env_cache";
            argo::toolchain::clear_vs_env_memory_cache();
            argo::test::RecordingNativeRunner count_runner;
            const auto cold_vs = argo::toolchain::discover_vs_env(
                count_runner, vs_cache_dir, "amd64", /*allow_fast_path=*/false);
            ctx.expect(cold_vs.has_value(), "live cold discover_vs_env (vcvarsall) succeeds");
            ctx.expect_eq(count_cmd_calls(count_runner), std::size_t{1},
                          "cold discover_vs_env invokes vcvarsall.bat exactly once");
            if (cold_vs) {
                ctx.expect(cold_vs->env_overrides.contains("INCLUDE") &&
                               cold_vs->env_overrides.contains("LIB"),
                           "cold discover_vs_env captures INCLUDE and LIB overrides");
            }

            // Clear in-process memory cache -> second call MUST hit fast-path disk JSON with
            // 0 cmd.exe AND 0 vswhere.exe calls!
            const std::size_t calls_after_cold = count_runner.recorded.size();
            argo::toolchain::clear_vs_env_memory_cache();
            const auto warm_vs = argo::toolchain::discover_vs_env(
                count_runner, vs_cache_dir, "amd64", /*allow_fast_path=*/false);
            ctx.expect(warm_vs.has_value(), "warm disk-cached discover_vs_env succeeds");
            ctx.expect_eq(count_cmd_calls(count_runner), std::size_t{1},
                          "disk-cached discover_vs_env invokes 0 additional vcvarsall.bat calls");
            ctx.expect_eq(count_runner.recorded.size(), calls_after_cold,
                          "fast-path disk-cached discover_vs_env invokes 0 vswhere.exe and 0 cmd.exe");

            // #24.1: discover_msvc_config persists supports_cpp23preview -> steady-state spawns
            // ZERO vswhere.exe, ZERO cmd.exe, and ZERO cl.exe /Zs subprocesses!
            argo::toolchain::clear_vs_env_memory_cache();
            argo::toolchain::clear_msvc_probe_cache();
            const auto msvc_cold = argo::toolchain::discover_msvc_config(
                count_runner, vs_cache_dir, /*allow_fast_path=*/false);
            ctx.expect(msvc_cold.has_value() && msvc_cold->supports_cpp23preview,
                       "first discover_msvc_config probes and persists supports_cpp23preview");
            const std::size_t calls_after_msvc_cold = count_runner.recorded.size();

            argo::toolchain::clear_vs_env_memory_cache();
            argo::toolchain::clear_msvc_probe_cache();
            const auto msvc_warm = argo::toolchain::discover_msvc_config(
                count_runner, vs_cache_dir, /*allow_fast_path=*/false);
            ctx.expect(msvc_warm.has_value() && msvc_warm->supports_cpp23preview,
                       "second discover_msvc_config loads persisted supports_cpp23preview");
            ctx.expect_eq(count_runner.recorded.size(), calls_after_msvc_cold,
                          "warm discover_msvc_config spawns ZERO subprocesses (0 vswhere, 0 cmd, 0 cl /Zs)");
            argo::toolchain::clear_vs_env_memory_cache();
            argo::toolchain::clear_msvc_probe_cache();

            const auto llvm = argo::toolchain::discover_windows_llvm_tools(
                fast_vs ? fast_vs->install_dir : std::filesystem::path{});
            ctx.expect(!llvm.clangxx_exe.empty() && !llvm.clang_cl_exe.empty() &&
                           !llvm.clang_scan_deps_exe.empty() && !llvm.lld_link_exe.empty() &&
                           !llvm.llvm_lib_exe.empty(),
                       "discover_windows_llvm_tools locates all VS 18 LLVM binaries");
        }

        // 20b. Live MsvcToolchain E2E: std.ixx -> std.ifc+std.obj, internal partition +
        //      primary interface + Early-Cutoff + /Zs + /sourceDependencies JSON +
        //      C17 .c + lib.exe .lib + link.exe .dll (__declspec(dllexport)) + .exe + @rsp!
        if (auto msvc_cfg = argo::toolchain::discover_msvc_config(live_runner)) {
            msvc_cfg->use_global_std_cache = false;
            const MsvcToolchain real_msvc(*msvc_cfg);

            const auto mdir = tmp->path() / "live_msvc_e2e";
            ctx.expect(argo::fs::create_directories(mdir).has_value(), "create live_msvc_e2e dir");

            const auto std_paths =
                real_msvc.ensure_std_module(mdir / "std", debug_opts, live_runner);
            ctx.expect(std_paths.has_value(), "live MSVC ensure_std_module builds std.ifc+std.obj");
            if (std_paths) {
                ctx.expect(argo::fs::exists(std_paths->pcm).value_or(false) &&
                               argo::fs::exists(std_paths->obj).value_or(false),
                           "live MSVC std.ifc and std.obj exist on disk");

                // Cache hit check (0 invocations)
                FakeProcessRunner zero_runner;
                const auto std_hit =
                    real_msvc.ensure_std_module(mdir / "std", debug_opts, zero_runner);
                ctx.expect(std_hit.has_value() && zero_runner.recorded.empty(),
                           "live MSVC ensure_std_module hits cache with 0 commands");

                // Write local header, internal partition, primary interface, C17 source, DLL, main
                const auto hdr = mdir / "local_const.h";
                const auto part_cppm = mdir / "msvc_demo_part.cppm";
                const auto mod_cppm = mdir / "msvc_demo.cppm";
                const auto c_src = mdir / "c_helper.c";
                const auto dll_cpp = mdir / "exports.cpp";
                const auto main_cpp = mdir / "main.cpp";

                ctx.expect(argo::fs::write_text_file(hdr, "#pragma once\n#define LOCAL_BONUS 2\n")
                               .has_value(),
                           "write local_const.h");
                ctx.expect(argo::fs::write_text_file(
                               part_cppm, "module msvc_demo:secret;\n"
                                          "int secret_num() { return 10; }\n")
                               .has_value(),
                           "write internal partition");
                ctx.expect(
                    argo::fs::write_text_file(
                        mod_cppm,
                        "export module msvc_demo;\n"
                        "import std;\n"
                        "import :secret;\n"
                        "export int compute_base() {\n"
                        "    return secret_num() + static_cast<int>(std::string_view(\"ok\").size());\n"
                        "}\n")
                        .has_value(),
                    "write primary module interface");
                ctx.expect(argo::fs::write_text_file(c_src,
                                                     "int c_ten(void) { return 10; }\n")
                               .has_value(),
                           "write c_helper.c");
                ctx.expect(
                    argo::fs::write_text_file(
                        dll_cpp,
                        "extern \"C\" __declspec(dllexport) int dll_twenty(void) { return 20; }\n")
                        .has_value(),
                    "write exports.cpp");
                ctx.expect(argo::fs::write_text_file(
                               main_cpp,
                               "#include \"local_const.h\"\n"
                               "import std;\n"
                               "import msvc_demo;\n"
                               "extern \"C\" int c_ten(void);\n"
                               "extern \"C\" __declspec(dllimport) int dll_twenty(void);\n"
                               "int main() {\n"
                               "    const int total = compute_base() + c_ten() + dll_twenty() - LOCAL_BONUS;\n"
                               "    return total == 40 ? 0 : 1;\n"
                               "}\n")
                               .has_value(),
                           "write main.cpp");

                const auto part_ifc = mdir / "ifc" / "msvc_demo--secret.ifc";
                const auto part_obj = mdir / "obj" / "msvc_demo--secret.obj";
                const auto mod_ifc = mdir / "ifc" / "msvc_demo.ifc";
                const auto mod_obj = mdir / "obj" / "msvc_demo.obj";
                const auto c_obj = mdir / "obj" / "c_helper.obj";
                const auto dll_obj = mdir / "obj" / "exports.obj";
                const auto main_obj = mdir / "obj" / "main.obj";
                const auto main_dep = mdir / "obj" / "main.dep.json";

                const auto p_chg =
                    real_msvc.precompile_module(part_cppm, part_ifc, {}, debug_opts, live_runner);
                ctx.expect(p_chg.has_value() && *p_chg,
                           "live MSVC precompile_module(internal partition) succeeds");
                ctx.expect(real_msvc.compile_pcm_to_obj(part_ifc, part_obj, {}, debug_opts,
                                                        live_runner)
                               .has_value(),
                           "live MSVC compile_pcm_to_obj commits sidecar .obj");

                const std::array<ModuleMapping, 2> mod_deps{
                    ModuleMapping{"std", std_paths->pcm},
                    ModuleMapping{"msvc_demo:secret", part_ifc},
                };
                const auto m_chg1 = real_msvc.precompile_module(mod_cppm, mod_ifc, mod_deps,
                                                                debug_opts, live_runner);
                ctx.expect(m_chg1.has_value() && *m_chg1,
                           "live MSVC precompile_module(primary) succeeds");
                const auto m_chg2 = real_msvc.precompile_module(mod_cppm, mod_ifc, mod_deps,
                                                                debug_opts, live_runner);
                ctx.expect(m_chg2.has_value() && !*m_chg2,
                           "live MSVC identical .ifc triggers Early-Cutoff (changed == false)");
                ctx.expect(real_msvc.compile_pcm_to_obj(mod_ifc, mod_obj, mod_deps, debug_opts,
                                                        live_runner)
                               .has_value(),
                           "live MSVC compile_pcm_to_obj(primary) succeeds");

                ctx.expect(
                    real_msvc.compile_c_source(c_src, c_obj, debug_opts, live_runner).has_value(),
                    "live MSVC compile_c_source(C17) succeeds");
                const auto static_lib = mdir / real_msvc.static_lib_filename("msvc_demo");
                const std::array<std::filesystem::path, 3> lib_objs{part_obj, mod_obj, c_obj};
                ctx.expect(real_msvc.archive_static_lib(lib_objs, static_lib, live_runner)
                               .has_value(),
                           "live MSVC lib.exe archive_static_lib produces .lib");

                // Build DLL + import .lib
                ctx.expect(real_msvc.compile_source(dll_cpp, dll_obj, {}, debug_opts, live_runner)
                               .has_value(),
                           "live MSVC compile DLL source succeeds");
                const auto dll_path = mdir / real_msvc.shared_lib_filename("exports");
                const auto imp_lib = mdir / real_msvc.import_lib_filename("exports");
                const std::array<std::filesystem::path, 1> dll_objs{dll_obj};
                ctx.expect(
                    real_msvc.link_shared_lib(dll_objs, dll_path, debug_opts, live_runner)
                        .has_value(),
                    "live MSVC link_shared_lib produces .dll + import .lib");
                ctx.expect(argo::fs::exists(dll_path).value_or(false) &&
                               argo::fs::exists(imp_lib).value_or(false),
                           "live MSVC exports.dll and exports.lib exist on disk");

                // Check + compile main.cpp with /sourceDependencies JSON
                auto main_opts = debug_opts;
                main_opts.include_dirs = {mdir.string()};
                main_opts.depfile = main_dep;
                const std::array<ModuleMapping, 3> main_deps{
                    ModuleMapping{"std", std_paths->pcm},
                    ModuleMapping{"msvc_demo:secret", part_ifc},
                    ModuleMapping{"msvc_demo", mod_ifc},
                };
                ctx.expect(real_msvc.check_source(main_cpp, main_deps, main_opts, live_runner)
                               .has_value(),
                           "live MSVC check_source (/Zs) succeeds");
                ctx.expect(
                    real_msvc.compile_source(main_cpp, main_obj, main_deps, main_opts, live_runner)
                        .has_value(),
                    "live MSVC compile_source with /sourceDependencies succeeds");

                const auto dep_json = argo::fs::read_text_file(main_dep);
                ctx.expect(dep_json.has_value(), "live MSVC wrote /sourceDependencies JSON");
                if (dep_json) {
                    const auto parsed_deps = argo::cas::parse_msvc_depfile_json(*dep_json);
                    ctx.expect(parsed_deps.has_value(),
                               "parse_msvc_depfile_json parses live cl.exe /sourceDependencies");
                    if (parsed_deps) {
                        const bool has_hdr = std::ranges::any_of(
                            *parsed_deps, [](const std::filesystem::path& p) {
                                return p.filename() == "local_const.h";
                            });
                        ctx.expect(has_hdr,
                                   "live /sourceDependencies JSON includes local_const.h");
                    }
                }

                // Link & execute against static .lib + DLL import .lib + std.obj!
                auto link_opts = debug_opts;
                link_opts.links = {static_lib.string(), imp_lib.string()};
                const auto exe_path = mdir / ("msvc_app" + std::string(real_msvc.exe_extension()));
                const std::array<std::filesystem::path, 2> exe_objs{main_obj, std_paths->obj};
                ctx.expect(
                    real_msvc.link_executable(exe_objs, exe_path, link_opts, live_runner)
                        .has_value(),
                    "live MSVC link_executable succeeds with .lib and DLL import .lib");

                const auto run_res = live_runner.run(
                    argo::process::CommandSpec{{exe_path.string()}, mdir, /*capture_output=*/true});
                ctx.expect(run_res.has_value() && run_res->exit_code == 0,
                           "live MSVC C++23 module + C17 + DLL binary runs and exits 0");

                // Live >8192-byte @rsp compile test on real cl.exe!
                auto rsp_opts = debug_opts;
                rsp_opts.include_dirs = {mdir.string()};
                for (int i = 0; i < 350; ++i) {
                    rsp_opts.defines.push_back(std::format("ARGO_LIVE_RSP_DEFINE_{}=1", i));
                }
                const auto rsp_obj = mdir / "obj" / "main_rsp.obj";
                ctx.expect(
                    real_msvc.compile_source(main_cpp, rsp_obj, main_deps, rsp_opts, live_runner)
                        .has_value(),
                    "live MSVC cl.exe compiles cleanly via >8192-byte @rsp spill");

                // #25 LIVE MSVC PGO E2E on VS 18:
                // pgo_generate (/GL + /GENPROFILE + /PGD) -> run instrumented .exe (pgort140.dll)
                // -> merge_msvc_pgo_profiles (pgomgr.exe /merge) -> pgo_use (/USEPROFILE:PGD=)
                // -> run optimized .exe!
                {
                    const auto pgo_dir = mdir / "pgo_live";
                    ctx.expect(argo::fs::create_directories(pgo_dir).has_value(),
                               "create live MSVC PGO dir");
                    const auto pgo_src = pgo_dir / "pgo_app.cpp";
                    ctx.expect(argo::fs::write_text_file(
                                   pgo_src,
                                   "import std;\n"
                                   "__declspec(noinline) int hot_add(int n) {\n"
                                   "    int acc = 0;\n"
                                   "    for (int i = 1; i <= n; ++i) { acc += i; }\n"
                                   "    return acc;\n"
                                   "}\n"
                                   "int main() {\n"
                                   "    const int sum = hot_add(10);\n"
                                   "    return sum == 55 ? 0 : 1;\n"
                                   "}\n")
                                   .has_value(),
                               "write pgo_app.cpp");

                    auto gen_opts = release_opts;
                    gen_opts.opt_level = 2;
                    gen_opts.pgo_generate = true;
                    const auto pgo_std =
                        real_msvc.ensure_std_module(pgo_dir / "std", gen_opts, live_runner);
                    ctx.expect(pgo_std.has_value(), "live MSVC PGO build std.ifc+std.obj");
                    if (pgo_std) {
                        const std::array<ModuleMapping, 1> pgo_std_dep{
                            ModuleMapping{"std", pgo_std->pcm}};
                        const auto pgo_obj = pgo_dir / "pgo_app.obj";
                        const auto inst_exe = pgo_dir / "pgo_inst.exe";
                        const auto raw_pgd = pgo_dir / "pgo_inst.pgd";

                        ctx.expect(real_msvc
                                       .compile_source(pgo_src, pgo_obj, pgo_std_dep, gen_opts,
                                                       live_runner)
                                       .has_value(),
                                   "live MSVC PGO compile with /GL succeeds");
                        const std::array<std::filesystem::path, 2> pgo_objs{pgo_obj, pgo_std->obj};
                        ctx.expect(real_msvc
                                       .link_executable(pgo_objs, inst_exe, gen_opts, live_runner)
                                       .has_value(),
                                   "live MSVC PGO /GENPROFILE link succeeds");
                        ctx.expect(argo::fs::exists(raw_pgd).value_or(false),
                                   "live MSVC /GENPROFILE produced .pgd database");

                        // Ensure pgort140.dll (next to cl.exe) is on PATH when running instrumented exe.
                        auto run_env = msvc_cfg->env_overrides;
                        const auto cl_dir = std::filesystem::path(msvc_cfg->compiler).parent_path();
                        if (!run_env.contains("PATH")) {
                            const char* cur_path = std::getenv("PATH");
                            run_env["PATH"] = cl_dir.string() +
                                              (cur_path ? (";" + std::string(cur_path)) : "");
                        }
                        argo::process::CommandSpec inst_spec;
                        inst_spec.args = {inst_exe.string()};
                        inst_spec.working_dir = pgo_dir;
                        inst_spec.capture_output = true;
                        inst_spec.env_overrides = run_env;
                        const auto inst_run = live_runner.run(inst_spec);
                        ctx.expect(inst_run.has_value() && inst_run->exit_code == 0,
                                   "live MSVC PGO instrumented .exe runs and exits 0");

                        // Verify at least one .pgc file was emitted
                        bool found_pgc = false;
                        std::error_code dir_ec;
                        for (const auto& e : std::filesystem::directory_iterator(pgo_dir, dir_ec)) {
                            if (e.is_regular_file() && e.path().extension() == ".pgc") {
                                found_pgc = true;
                                break;
                            }
                        }
                        ctx.expect(found_pgc, "live MSVC PGO instrumented run emitted .pgc file");

                        const auto merged_pgd = pgo_dir / "merged" / "pgo_merged.pgd";
                        const auto merge_res = argo::toolchain::merge_msvc_pgo_profiles(
                            raw_pgd, merged_pgd, run_env, live_runner);
                        ctx.expect(merge_res.has_value() &&
                                       argo::fs::exists(merged_pgd).value_or(false),
                                   "live merge_msvc_pgo_profiles (pgomgr.exe) succeeds");

                        if (merge_res) {
                            auto use_opts = release_opts;
                            use_opts.opt_level = 2;
                            use_opts.pgo_use = *merge_res;
                            const auto opt_exe = pgo_dir / "pgo_opt.exe";
                            ctx.expect(
                                real_msvc
                                    .link_executable(pgo_objs, opt_exe, use_opts, live_runner)
                                    .has_value(),
                                "live MSVC PGO /USEPROFILE:PGD= link succeeds");
                            const auto opt_run = live_runner.run(argo::process::CommandSpec{
                                {opt_exe.string()}, pgo_dir, /*capture_output=*/true});
                            ctx.expect(opt_run.has_value() && opt_run->exit_code == 0,
                                       "live MSVC PGO-optimized .exe runs and exits 0");
                        }
                    }
                }
            }
        }

        // 20c. Live ClangClToolchain E2E: std.ixx -> std.pcm+std.obj, user .cppm,
        //      Early-Cutoff, /Zs, Makefile depfile, C17, llvm-lib, lld-link DLL + EXE + run!
        if (auto ccl_cfg = argo::toolchain::discover_clang_cl_config(live_runner)) {
            ccl_cfg->use_global_std_cache = false;
            const ClangClToolchain real_ccl(*ccl_cfg);

            const auto cdir = tmp->path() / "live_clang_cl_e2e";
            ctx.expect(argo::fs::create_directories(cdir).has_value(),
                       "create live_clang_cl_e2e dir");

            const auto std_paths =
                real_ccl.ensure_std_module(cdir / "std", debug_opts, live_runner);
            ctx.expect(std_paths.has_value(),
                       "live clang-cl ensure_std_module builds std.pcm+std.obj");
            if (std_paths) {
                const auto mod_cppm = cdir / "ccl_mod.cppm";
                const auto c_src = cdir / "ccl_c.c";
                const auto dll_cpp = cdir / "ccl_dll.cpp";
                const auto main_cpp = cdir / "main.cpp";

                ctx.expect(
                    argo::fs::write_text_file(
                        mod_cppm,
                        "export module ccl_mod;\n"
                        "import std;\n"
                        "export int mod_val() { return static_cast<int>(std::string_view(\"hi\").size()) + 18; }\n")
                        .has_value(),
                    "write ccl_mod.cppm");
                ctx.expect(argo::fs::write_text_file(c_src, "int c_two(void) { return 2; }\n")
                               .has_value(),
                           "write ccl_c.c");
                ctx.expect(
                    argo::fs::write_text_file(
                        dll_cpp,
                        "extern \"C\" __declspec(dllexport) int dll_twenty(void) { return 20; }\n")
                        .has_value(),
                    "write ccl_dll.cpp");
                ctx.expect(argo::fs::write_text_file(
                               main_cpp,
                               "import std;\n"
                               "import ccl_mod;\n"
                               "extern \"C\" int c_two(void);\n"
                               "extern \"C\" __declspec(dllimport) int dll_twenty(void);\n"
                               "int main() { return (mod_val() + c_two() + dll_twenty()) == 42 ? 0 : 1; }\n")
                               .has_value(),
                           "write clang-cl main.cpp");

                const auto mod_pcm = cdir / "pcm" / "ccl_mod.pcm";
                const auto mod_obj = cdir / "obj" / "ccl_mod.obj";
                const auto c_obj = cdir / "obj" / "ccl_c.obj";
                const auto dll_obj = cdir / "obj" / "ccl_dll.obj";
                const auto main_obj = cdir / "obj" / "main.obj";
                const auto main_dep = cdir / "obj" / "main.d";

                const std::array<ModuleMapping, 1> std_dep{ModuleMapping{"std", std_paths->pcm}};
                const auto chg1 =
                    real_ccl.precompile_module(mod_cppm, mod_pcm, std_dep, debug_opts, live_runner);
                ctx.expect(chg1.has_value() && *chg1, "live clang-cl precompile_module succeeds");
                const auto chg2 =
                    real_ccl.precompile_module(mod_cppm, mod_pcm, std_dep, debug_opts, live_runner);
                ctx.expect(chg2.has_value() && !*chg2,
                           "live clang-cl identical .pcm triggers Early-Cutoff");
                ctx.expect(real_ccl.compile_pcm_to_obj(mod_pcm, mod_obj, std_dep, debug_opts,
                                                       live_runner)
                               .has_value(),
                           "live clang-cl compile_pcm_to_obj succeeds");

                ctx.expect(
                    real_ccl.compile_c_source(c_src, c_obj, debug_opts, live_runner).has_value(),
                    "live clang-cl compile_c_source succeeds");
                const auto lib_path = cdir / real_ccl.static_lib_filename("ccl_mod");
                const std::array<std::filesystem::path, 2> lib_objs{mod_obj, c_obj};
                ctx.expect(real_ccl.archive_static_lib(lib_objs, lib_path, live_runner).has_value(),
                           "live clang-cl llvm-lib archive_static_lib succeeds");

                ctx.expect(real_ccl.compile_source(dll_cpp, dll_obj, {}, debug_opts, live_runner)
                               .has_value(),
                           "live clang-cl compile DLL source succeeds");
                const auto dll_path = cdir / real_ccl.shared_lib_filename("ccl_dll");
                const auto imp_lib = cdir / real_ccl.import_lib_filename("ccl_dll");
                const std::array<std::filesystem::path, 1> dll_objs{dll_obj};
                ctx.expect(
                    real_ccl.link_shared_lib(dll_objs, dll_path, debug_opts, live_runner)
                        .has_value(),
                    "live clang-cl lld-link link_shared_lib produces .dll + .lib");

                const std::array<ModuleMapping, 2> main_deps{
                    ModuleMapping{"std", std_paths->pcm},
                    ModuleMapping{"ccl_mod", mod_pcm},
                };
                auto main_opts = debug_opts;
                main_opts.depfile = main_dep;
                ctx.expect(real_ccl.check_source(main_cpp, main_deps, main_opts, live_runner)
                               .has_value(),
                           "live clang-cl check_source (/Zs) succeeds");
                ctx.expect(
                    real_ccl.compile_source(main_cpp, main_obj, main_deps, main_opts, live_runner)
                        .has_value(),
                    "live clang-cl compile_source with Makefile depfile succeeds");
                const auto dep_txt = argo::fs::read_text_file(main_dep);
                ctx.expect(dep_txt.has_value() && dep_txt->find("main.cpp") != std::string::npos,
                           "live clang-cl emitted valid Makefile depfile");

                auto link_opts = debug_opts;
                link_opts.links = {lib_path.string(), imp_lib.string()};
                const auto exe_path = cdir / ("ccl_app" + std::string(real_ccl.exe_extension()));
                const std::array<std::filesystem::path, 2> exe_objs{main_obj, std_paths->obj};
                ctx.expect(
                    real_ccl.link_executable(exe_objs, exe_path, link_opts, live_runner)
                        .has_value(),
                    "live clang-cl lld-link link_executable succeeds");

                const auto run_res = live_runner.run(
                    argo::process::CommandSpec{{exe_path.string()}, cdir, /*capture_output=*/true});
                ctx.expect(run_res.has_value() && run_res->exit_code == 0,
                           "live clang-cl C++23 module + C17 + DLL binary runs and exits 0");

                // #24.3 & #24.4 live clang-cl -O3 + ThinLTO /lldltocache smoke test
                {
                    auto o3_thin = release_opts;
                    o3_thin.opt_level = 3;
                    o3_thin.lto = "thin";
                    o3_thin.lto_cache_dir = cdir / "thinlto_cache";
                    const auto o3_src = cdir / "o3_thin.cpp";
                    const auto o3_obj = cdir / "obj" / "o3_thin.obj";
                    const auto o3_exe = cdir / "o3_thin.exe";
                    ctx.expect(argo::fs::write_text_file(
                                   o3_src,
                                   "int main() { volatile int x = 21; return (x * 2 == 42) ? 0 : 1; }\n")
                                   .has_value(),
                               "write o3_thin.cpp");
                    ctx.expect(real_ccl.compile_source(o3_src, o3_obj, {}, o3_thin, live_runner)
                                   .has_value(),
                               "live clang-cl opt_level=3 (/clang:-O3) + ThinLTO compile succeeds");
                    const std::array<std::filesystem::path, 1> o3_objs{o3_obj};
                    ctx.expect(real_ccl.link_executable(o3_objs, o3_exe, o3_thin, live_runner)
                                   .has_value(),
                               "live clang-cl ThinLTO /lldltocache link succeeds");
                    ctx.expect(argo::fs::exists(o3_thin.lto_cache_dir).value_or(false),
                               "live clang-cl ThinLTO cache directory exists");
                    const auto o3_run = live_runner.run(argo::process::CommandSpec{
                        {o3_exe.string()}, cdir, /*capture_output=*/true});
                    ctx.expect(o3_run.has_value() && o3_run->exit_code == 0,
                               "live clang-cl -O3 ThinLTO binary runs and exits 0");
                }
            }
        }

        // 20d. Live Windows ClangToolchain (clang++.exe MSVC ABI) E2E:
        //      std.ixx + user .cppm (Early-Cutoff) + consumer .cpp + llvm-lib .lib +
        //      __declspec(dllexport) .dll + link & run .exe!
        if (auto win_clang_cfg = argo::toolchain::discover_clang_config()) {
            ctx.expect(win_clang_cfg->msvc_abi,
                       "Windows discover_clang_config sets msvc_abi = true");
            win_clang_cfg->use_global_std_cache = false;
            const ClangToolchain real_win_clang(*win_clang_cfg);

            const auto wdir = tmp->path() / "live_win_clang_e2e";
            ctx.expect(argo::fs::create_directories(wdir).has_value(),
                       "create live_win_clang_e2e dir");

            const auto std_paths =
                real_win_clang.ensure_std_module(wdir / "std", debug_opts, live_runner);
            ctx.expect(std_paths.has_value(),
                       "live Win Clang ensure_std_module builds std.pcm+std.obj");
            if (std_paths) {
                ctx.expect(std_paths->obj.extension() == ".obj",
                           "live Win Clang std object uses .obj extension");
                const auto mod_cppm = wdir / "wclang_mod.cppm";
                const auto dll_cpp = wdir / "wclang_dll.cpp";
                const auto main_cpp = wdir / "main.cpp";
                ctx.expect(
                    argo::fs::write_text_file(
                        mod_cppm,
                        "export module wclang_mod;\n"
                        "import std;\n"
                        "export int wval() { return static_cast<int>(std::string_view(\"win\").size()) + 19; }\n")
                        .has_value(),
                    "write wclang_mod.cppm");
                ctx.expect(
                    argo::fs::write_text_file(
                        dll_cpp,
                        "extern \"C\" __declspec(dllexport) int wdll_twenty(void) { return 20; }\n")
                        .has_value(),
                    "write wclang_dll.cpp");
                ctx.expect(argo::fs::write_text_file(
                               main_cpp,
                               "import std;\n"
                               "import wclang_mod;\n"
                               "extern \"C\" __declspec(dllimport) int wdll_twenty(void);\n"
                               "int main() { return (wval() + wdll_twenty()) == 42 ? 0 : 1; }\n")
                               .has_value(),
                           "write Win Clang main.cpp");

                const auto mod_pcm = wdir / "pcm" / "wclang_mod.pcm";
                const auto mod_obj = wdir / "obj" / "wclang_mod.obj";
                const auto dll_obj = wdir / "obj" / "wclang_dll.obj";
                const auto main_obj = wdir / "obj" / "main.obj";
                ctx.expect(argo::fs::create_directories(wdir / "pcm").has_value() &&
                               argo::fs::create_directories(wdir / "obj").has_value(),
                           "create Win Clang pcm/obj dirs");

                const std::array<ModuleMapping, 1> std_dep{ModuleMapping{"std", std_paths->pcm}};
                const auto chg1 = real_win_clang.precompile_module(mod_cppm, mod_pcm, std_dep,
                                                                   debug_opts, live_runner);
                ctx.expect(chg1.has_value() && *chg1, "live Win Clang precompile_module succeeds");
                const auto chg2 = real_win_clang.precompile_module(mod_cppm, mod_pcm, std_dep,
                                                                   debug_opts, live_runner);
                ctx.expect(chg2.has_value() && !*chg2,
                           "live Win Clang identical .pcm triggers Early-Cutoff");
                ctx.expect(real_win_clang
                               .compile_pcm_to_obj(mod_pcm, mod_obj, std_dep, debug_opts,
                                                   live_runner)
                               .has_value(),
                           "live Win Clang compile_pcm_to_obj succeeds");

                const auto lib_path = wdir / real_win_clang.static_lib_filename("wclang_mod");
                const std::array<std::filesystem::path, 1> lib_objs{mod_obj};
                ctx.expect(real_win_clang.archive_static_lib(lib_objs, lib_path, live_runner)
                               .has_value(),
                           "live Win Clang llvm-lib archive_static_lib succeeds");

                ctx.expect(real_win_clang
                               .compile_source(dll_cpp, dll_obj, {}, debug_opts, live_runner)
                               .has_value(),
                           "live Win Clang compile DLL source succeeds");
                const auto dll_path = wdir / real_win_clang.shared_lib_filename("wclang_dll");
                const auto imp_lib = wdir / real_win_clang.import_lib_filename("wclang_dll");
                const std::array<std::filesystem::path, 1> dll_objs{dll_obj};
                ctx.expect(real_win_clang
                               .link_shared_lib(dll_objs, dll_path, debug_opts, live_runner)
                               .has_value(),
                           "live Win Clang link_shared_lib produces .dll + .lib");
                ctx.expect(argo::fs::exists(dll_path).value_or(false) &&
                               argo::fs::exists(imp_lib).value_or(false),
                           "live Win Clang wclang_dll.dll and wclang_dll.lib exist");

                const std::array<ModuleMapping, 2> main_deps{
                    ModuleMapping{"std", std_paths->pcm},
                    ModuleMapping{"wclang_mod", mod_pcm},
                };
                ctx.expect(real_win_clang
                               .compile_source(main_cpp, main_obj, main_deps, debug_opts,
                                               live_runner)
                               .has_value(),
                           "live Win Clang compile_source(main.cpp) succeeds");

                auto link_opts = debug_opts;
                link_opts.links = {lib_path.string(), imp_lib.string()};
                const auto exe_path =
                    wdir / ("wclang_app" + std::string(real_win_clang.exe_extension()));
                const std::array<std::filesystem::path, 2> exe_objs{main_obj, std_paths->obj};
                ctx.expect(real_win_clang
                               .link_executable(exe_objs, exe_path, link_opts, live_runner)
                               .has_value(),
                           "live Win Clang link_executable succeeds");

                const auto run_res = live_runner.run(
                    argo::process::CommandSpec{{exe_path.string()}, wdir, /*capture_output=*/true});
                ctx.expect(run_res.has_value() && run_res->exit_code == 0,
                           "live Win Clang C++23 module + DLL binary runs and exits 0");
            }
        }
    }
#endif

    // 21. MSVC `cl.exe` echoed source-filename filtering (exit 0 silenced, warnings/errors &
    //     non-zero exits preserved verbatim)
    {
        // 21a. Pure `strip_msvc_source_echo` unit checks
        ctx.expect_eq(argo::toolchain::strip_msvc_source_echo("std.ixx\r\n", "std.ixx"),
                      std::string(""), "strips exact CRLF echoed std.ixx");
        ctx.expect_eq(
            argo::toolchain::strip_msvc_source_echo("SHA256.CPPM\n",
                                                    R"(crates\argo-core\src\sha256.cppm)"),
            std::string(""), "strips case-insensitive basename from full path");
        ctx.expect_eq(argo::toolchain::strip_msvc_source_echo("ui.cppm", "ui.cppm"),
                      std::string(""), "strips echoed filename without trailing newline");

        const std::string warn_out =
            "ui.cppm\r\n"
            "ui.cppm(42): warning C4244: 'conversion' from 'double' to 'int'\r\n"
            "ui.cppm(10): note: see declaration of 'x'\r\n";
        ctx.expect_eq(
            argo::toolchain::strip_msvc_source_echo(warn_out, "src/ui.cppm"),
            std::string("ui.cppm(42): warning C4244: 'conversion' from 'double' to 'int'\r\n"
                        "ui.cppm(10): note: see declaration of 'x'\r\n"),
            "strips echoed filename while preserving warning and note lines verbatim");

        ctx.expect_eq(argo::toolchain::strip_msvc_source_echo("other.cpp\r\n", "main.cpp"),
                      std::string("other.cpp\r\n"),
                      "does not strip non-matching filename line");

        // 21b. End-to-end MsvcToolchain compile output filtering on std::cerr
        struct ScopedCerrCapture {
            std::ostringstream oss;
            std::streambuf* old_buf = nullptr;
            ScopedCerrCapture() : old_buf(std::cerr.rdbuf(oss.rdbuf())) {}
            ~ScopedCerrCapture() {
                std::cerr.rdbuf(old_buf);
            }
        };

        argo::toolchain::MsvcConfig echo_cfg;
        echo_cfg.compiler = R"(C:\VS\bin\cl.exe)";
        echo_cfg.std_ixx = R"(C:\VS\modules\std.ixx)";
        const argo::toolchain::MsvcToolchain echo_tc(echo_cfg);

        // Exit 0 + filename-only stdout -> completely silent on stderr
        {
            FakeProcessRunner out_runner;
            out_runner.next_exit_code = 0;
            out_runner.default_output = "main.cpp\r\n";
            ScopedCerrCapture cap;
            const auto r = echo_tc.compile_source(
                "src/main.cpp", tmp->path() / "echo_test" / "main.obj", {}, debug_opts, out_runner);
            ctx.expect(r.has_value(), "MsvcToolchain::compile_source exit 0 succeeds");
            ctx.expect_eq(cap.oss.str(), std::string(""),
                          "MsvcToolchain silences filename-only cl.exe stdout on exit 0");
        }

        // Exit 0 + filename + warning -> strips filename, preserves warning verbatim
        {
            FakeProcessRunner out_runner;
            out_runner.next_exit_code = 0;
            out_runner.default_output =
                "sha256.cppm\r\n"
                "src\\sha256.cppm(19): warning C4101: 'unused': unreferenced local variable\r\n";
            ScopedCerrCapture cap;
            const auto r = echo_tc.check_source("src/sha256.cppm", {}, debug_opts, out_runner);
            ctx.expect(r.has_value(), "MsvcToolchain::check_source exit 0 with warning succeeds");
            ctx.expect_eq(
                cap.oss.str(),
                std::string(
                    "src\\sha256.cppm(19): warning C4101: 'unused': unreferenced local variable\r\n"),
                "MsvcToolchain strips filename echo but preserves warning verbatim on exit 0");
        }

        // Non-zero exit -> preserves full cl.exe output verbatim (including filename + error)
        {
            FakeProcessRunner out_runner;
            out_runner.next_exit_code = 2;
            out_runner.default_output =
                "main.cpp\r\n"
                "src\\main.cpp(7): error C2065: 'bad_sym': undeclared identifier\r\n";
            ScopedCerrCapture cap;
            const auto r = echo_tc.compile_source(
                "src/main.cpp", tmp->path() / "echo_test" / "fail.obj", {}, debug_opts, out_runner);
            ctx.expect(!r.has_value(), "MsvcToolchain::compile_source non-zero exit fails");
            ctx.expect_eq(cap.oss.str(), out_runner.default_output,
                          "MsvcToolchain preserves full cl.exe output verbatim on non-zero exit");
        }
    }

    return ctx.summary();
}
