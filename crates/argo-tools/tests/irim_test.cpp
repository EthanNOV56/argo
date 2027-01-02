import std;
import argo.test;
import argo.toolchain;
import argo.build.irim;

namespace {

[[nodiscard]] bool has_flag(const std::vector<std::string>& flags, std::string_view target) {
    return std::ranges::find(flags, target) != flags.end();
}

} // namespace

int main() {
    argo::test::Context ctx;
    using argo::build::build_irim_passes;
    using argo::build::IrimMode;
    using argo::toolchain::BuildProfile;
    using argo::toolchain::CompileOptions;

    // Seed base options with conflicting sanitizers, hardening defines, and normal user flags
    CompileOptions base = CompileOptions::for_profile(BuildProfile::Release);
    base.flags = {
        "-Wall",
        "-Wextra",
        "-fsanitize=thread",
        "-fsanitize-recover=undefined",
        "-ftrivial-auto-var-init=zero",
        "-D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_FAST",
        "-fno-omit-frame-pointer",
    };
    base.defines = {"MY_FEATURE=1", "_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_NONE"};
    base.include_dirs = {"include"};
    base.links = {"m"};

    // 1. StrictAsanUbsan pass
    {
        const auto passes = build_irim_passes(base, IrimMode::StrictAsanUbsan);
        ctx.expect_eq(passes.size(), std::size_t{1}, "StrictAsanUbsan produces 1 pass");
        if (passes.size() == 1) {
            const auto& p = passes[0];
            ctx.expect_eq(p.name, std::string("asan-ubsan"), "pass name == asan-ubsan");
            ctx.expect_eq(p.target_subdir, std::string("irim-asan"), "target_subdir == irim-asan");
            ctx.expect(p.opts.debug, "irim forces debug info on");

            // User flags preserved
            ctx.expect(has_flag(p.opts.flags, "-Wall"), "preserves -Wall");
            ctx.expect(has_flag(p.opts.flags, "-Wextra"), "preserves -Wextra");
            ctx.expect_eq(p.opts.include_dirs.size(), std::size_t{1}, "preserves include_dirs");
            ctx.expect_eq(p.opts.links.size(), std::size_t{1}, "preserves links");
            ctx.expect_eq(p.opts.defines.size(), std::size_t{1},
                          "strips conflicting _LIBCPP_HARDENING_MODE define, keeps MY_FEATURE=1");
            if (p.opts.defines.size() == 1) {
                ctx.expect_eq(p.opts.defines[0], std::string("MY_FEATURE=1"),
                              "keeps MY_FEATURE=1 define");
            }

            // Conflicting flags stripped
            ctx.expect(!has_flag(p.opts.flags, "-fsanitize=thread"),
                       "strips conflicting -fsanitize=thread");
            ctx.expect(!has_flag(p.opts.flags, "-fsanitize-recover=undefined"),
                       "strips conflicting -fsanitize-recover=undefined");
            ctx.expect(!has_flag(p.opts.flags, "-ftrivial-auto-var-init=zero"),
                       "strips conflicting -ftrivial-auto-var-init=zero");
            ctx.expect(
                !has_flag(p.opts.flags, "-D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_FAST"),
                "strips conflicting hardening flag");

            // Required strict ASan+UBSan flags injected
            ctx.expect(has_flag(p.opts.flags,
                                "-fsanitize=address,undefined,leak,float-divide-by-zero,"
                                "implicit-conversion"),
                       "injects strict ASan+UBSan+LSan+implicit-conversion sanitizer set");
            ctx.expect(has_flag(p.opts.flags, "-fno-sanitize-recover=all"),
                       "injects -fno-sanitize-recover=all");
            ctx.expect(has_flag(p.opts.flags, "-fsanitize-address-use-after-scope"),
                       "injects -fsanitize-address-use-after-scope");
            ctx.expect(has_flag(p.opts.flags, "-fno-omit-frame-pointer"),
                       "injects -fno-omit-frame-pointer");
            ctx.expect(has_flag(p.opts.flags, "-ftrivial-auto-var-init=pattern"),
                       "injects -ftrivial-auto-var-init=pattern");
            ctx.expect(
                has_flag(p.opts.flags, "-D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_EXTENSIVE"),
                "injects extensive libc++ hardening mode");

            // ASAN_OPTIONS env configured
            const auto it = p.env.find("ASAN_OPTIONS");
            ctx.expect(it != p.env.end(), "ASAN_OPTIONS present in env");
            if (it != p.env.end()) {
                ctx.expect_eq(it->second,
                              std::string("detect_stack_use_after_return=1:strict_string_checks=1:"
                                          "check_initialization_order=1:strict_init_order=1"),
                              "ASAN_OPTIONS matches strict hardening profile");
            }
        }
    }

    // 2. Tsan pass strips conflicting ASan flags and isolates under irim-tsan
    {
        auto asan_base = base;
        asan_base.flags = {"-Wall", "-fsanitize=address,undefined",
                           "-fsanitize-address-use-after-scope"};
        const auto passes = build_irim_passes(asan_base, IrimMode::Tsan);
        ctx.expect_eq(passes.size(), std::size_t{1}, "Tsan produces 1 pass");
        if (passes.size() == 1) {
            const auto& p = passes[0];
            ctx.expect_eq(p.name, std::string("tsan"), "pass name == tsan");
            ctx.expect_eq(p.target_subdir, std::string("irim-tsan"), "target_subdir == irim-tsan");
            ctx.expect(has_flag(p.opts.flags, "-Wall"), "tsan preserves -Wall");
            ctx.expect(!has_flag(p.opts.flags, "-fsanitize=address,undefined"),
                       "tsan strips conflicting ASan flag");
            ctx.expect(!has_flag(p.opts.flags, "-fsanitize-address-use-after-scope"),
                       "tsan strips ASan-only use-after-scope flag");
            ctx.expect(has_flag(p.opts.flags, "-fsanitize=thread"), "injects -fsanitize=thread");
            ctx.expect(has_flag(p.opts.flags, "-fno-sanitize-recover=all"),
                       "tsan injects -fno-sanitize-recover=all");
            ctx.expect(has_flag(p.opts.flags, "-fno-omit-frame-pointer"),
                       "tsan injects -fno-omit-frame-pointer");
            ctx.expect(
                has_flag(p.opts.flags, "-D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_EXTENSIVE"),
                "tsan injects extensive libc++ hardening mode");
            ctx.expect(p.env.empty(), "tsan does not inject ASAN_OPTIONS");
        }
    }

    // 3. Both mode produces [asan-ubsan, tsan] with disjoint target subdirs
    {
        const auto passes = build_irim_passes(base, IrimMode::Both);
        ctx.expect_eq(passes.size(), std::size_t{2}, "Both produces 2 passes");
        if (passes.size() == 2) {
            ctx.expect_eq(passes[0].name, std::string("asan-ubsan"), "pass[0] == asan-ubsan");
            ctx.expect_eq(passes[1].name, std::string("tsan"), "pass[1] == tsan");
            ctx.expect(passes[0].target_subdir != passes[1].target_subdir,
                       "passes use distinct target subdirs");
        }
    }

    // 4. Platform-aware Unix path (`is_windows = false`) preserves full strict passes & empty notes
    {
        const auto unix_passes = build_irim_passes(base, IrimMode::Both, "clang", false);
        ctx.expect_eq(unix_passes.size(), std::size_t{2}, "Unix Both produces 2 passes");
        const auto unix_notes = argo::build::irim_skip_notes(IrimMode::Both, "clang", false);
        ctx.expect(unix_notes.empty(), "Unix irim produces zero skip notes");
    }

    // 5. Windows MSVC: `/fsanitize=address`, strips `/RTC*` & conflicting flags, skips UBSan/LSan/TSan
    {
        CompileOptions msvc_base = CompileOptions::for_profile(BuildProfile::Release);
        msvc_base.flags = {
            "/W4",
            "/RTC1",
            "/RTCsu",
            "-fsanitize=thread",
            "/fsanitize=address",
            "-D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_FAST",
        };
        msvc_base.defines = {"WIN_APP=1", "_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_NONE"};

        const auto passes = build_irim_passes(msvc_base, IrimMode::Both, "msvc", true);
        ctx.expect_eq(passes.size(), std::size_t{1}, "Windows MSVC Both emits 1 ASan pass");
        if (passes.size() == 1) {
            const auto& p = passes[0];
            ctx.expect_eq(p.name, std::string("asan"), "MSVC pass name == asan");
            ctx.expect_eq(p.target_subdir, std::string("irim-asan"), "MSVC subdir == irim-asan");
            ctx.expect(p.opts.debug, "MSVC irim forces debug info on");
            ctx.expect(has_flag(p.opts.flags, "/W4"), "MSVC irim preserves /W4");
            ctx.expect(has_flag(p.opts.flags, "/fsanitize=address"),
                       "MSVC irim injects /fsanitize=address");
            ctx.expect(!has_flag(p.opts.flags, "/RTC1"), "MSVC irim strips /RTC1");
            ctx.expect(!has_flag(p.opts.flags, "/RTCsu"), "MSVC irim strips /RTCsu");
            ctx.expect(!has_flag(p.opts.flags, "-fsanitize=thread"),
                       "MSVC irim strips -fsanitize=thread");
            ctx.expect(
                !has_flag(p.opts.flags, "-D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_EXTENSIVE"),
                "MSVC irim does not inject libc++ hardening define");
            ctx.expect(has_flag(p.opts.link_flags, "/INCREMENTAL:NO"),
                       "MSVC irim adds /INCREMENTAL:NO link flag");
            ctx.expect_eq(p.opts.defines.size(), std::size_t{1},
                          "MSVC irim strips _LIBCPP_HARDENING_MODE define, keeps WIN_APP=1");
            ctx.expect(p.env.contains("ASAN_OPTIONS"), "MSVC irim sets ASAN_OPTIONS");
        }

        const auto msvc_notes_both = argo::build::irim_skip_notes(IrimMode::Both, "msvc", true);
        ctx.expect(!msvc_notes_both.empty(), "MSVC Windows Both emits skip notes");
        if (!msvc_notes_both.empty()) {
            ctx.expect(msvc_notes_both[0].find("UBSan") != std::string::npos &&
                           msvc_notes_both[0].find("LSan") != std::string::npos &&
                           msvc_notes_both[0].find("TSan") != std::string::npos,
                       "MSVC Both note mentions UBSan, LSan, and TSan");
        }

        const auto msvc_tsan = build_irim_passes(msvc_base, IrimMode::Tsan, "msvc", true);
        ctx.expect(msvc_tsan.empty(), "Windows MSVC TSan returns empty pass list");
        const auto msvc_tsan_notes = argo::build::irim_skip_notes(IrimMode::Tsan, "msvc", true);
        ctx.expect(!msvc_tsan_notes.empty() &&
                       msvc_tsan_notes[0].find("TSan") != std::string::npos,
                   "Windows MSVC TSan note explains TSan is unsupported");
    }

    // 6. Windows Clang: ASan+UBSan without leak sanitizer or libc++ hardening,
    //    forcing release CRT (`-fms-runtime-lib=dll` / `static`) and `_DISABLE_STL_ANNOTATION`
    {
        auto win_clang_base = base;
        win_clang_base.profile = BuildProfile::Debug;
        win_clang_base.flags.push_back("-fms-runtime-lib=dll_dbg");
        const auto passes = build_irim_passes(win_clang_base, IrimMode::Both, "clang", true);
        ctx.expect_eq(passes.size(), std::size_t{1}, "Windows Clang Both emits 1 pass");
        if (passes.size() == 1) {
            const auto& p = passes[0];
            ctx.expect_eq(p.name, std::string("asan-ubsan"), "Win Clang pass name == asan-ubsan");
            ctx.expect_eq(p.target_subdir, std::string("irim-asan"), "Win Clang subdir == irim-asan");
            ctx.expect_eq(p.opts.crt, std::string("dynamic"),
                          "Win Clang pins dynamic release CRT");
            ctx.expect(has_flag(p.opts.flags, "-fms-runtime-lib=dll"),
                       "Win Clang injects -fms-runtime-lib=dll");
            ctx.expect(!has_flag(p.opts.flags, "-fms-runtime-lib=dll_dbg"),
                       "Win Clang strips -fms-runtime-lib=dll_dbg");
            ctx.expect(has_flag(p.opts.defines, "_DISABLE_STL_ANNOTATION"),
                       "Win Clang defines _DISABLE_STL_ANNOTATION");
            ctx.expect(has_flag(p.opts.flags, "-fsanitize=address,undefined,float-divide-by-zero,"
                                              "implicit-conversion"),
                       "Win Clang injects ASan+UBSan without leak");
            ctx.expect(has_flag(p.opts.flags, "-fno-omit-frame-pointer"),
                       "Win Clang injects -fno-omit-frame-pointer");
            const bool any_leak_or_libcpp =
                std::ranges::any_of(p.opts.flags, [](const std::string& f) {
                    return f.find("leak") != std::string::npos ||
                           f.find("_LIBCPP_HARDENING_MODE") != std::string::npos;
                });
            ctx.expect(!any_leak_or_libcpp,
                       "Win Clang omits -fsanitize=leak and _LIBCPP_HARDENING_MODE");
        }
        auto win_clang_static = base;
        win_clang_static.profile = BuildProfile::Debug;
        win_clang_static.crt = "static";
        win_clang_static.flags.push_back("-fms-runtime-lib=static_dbg");
        const auto static_passes =
            build_irim_passes(win_clang_static, IrimMode::StrictAsanUbsan, "clang", true);
        ctx.expect_eq(static_passes.size(), std::size_t{1}, "Win Clang static CRT emits 1 pass");
        if (static_passes.size() == 1) {
            const auto& p = static_passes[0];
            ctx.expect_eq(p.opts.crt, std::string("static"),
                          "Win Clang preserves static CRT selection");
            ctx.expect(has_flag(p.opts.flags, "-fms-runtime-lib=static"),
                       "Win Clang static CRT emits -fms-runtime-lib=static");
            ctx.expect(!has_flag(p.opts.flags, "-fms-runtime-lib=static_dbg"),
                       "Win Clang static CRT strips -fms-runtime-lib=static_dbg");
        }

        const auto notes = argo::build::irim_skip_notes(IrimMode::Both, "clang", true);
        ctx.expect(!notes.empty() && notes[0].find("LSan") != std::string::npos &&
                       notes[0].find("TSan") != std::string::npos,
                   "Win Clang Both note mentions LSan and TSan");

        const auto clang_tsan = build_irim_passes(base, IrimMode::Tsan, "clang", true);
        ctx.expect(clang_tsan.empty(), "Windows Clang TSan returns empty pass list");
    }

    // 7. Windows Clang-cl: ASan+UBSan using `/Oy-`, release CRT `/MD` (never `/MDd`),
    //    and `_DISABLE_STL_ANNOTATION`
    {
        auto cl_base = base;
        cl_base.profile = BuildProfile::Debug;
        cl_base.flags.push_back("/RTC1");
        cl_base.flags.push_back("/MDd");
        const auto passes = build_irim_passes(cl_base, IrimMode::StrictAsanUbsan, "clang-cl", true);
        ctx.expect_eq(passes.size(), std::size_t{1}, "Windows Clang-cl emits 1 pass");
        if (passes.size() == 1) {
            const auto& p = passes[0];
            ctx.expect_eq(p.opts.crt, std::string("dynamic"),
                          "Win Clang-cl pins dynamic release CRT");
            ctx.expect(has_flag(p.opts.flags, "/MD"), "Win Clang-cl injects /MD");
            ctx.expect(!has_flag(p.opts.flags, "/MDd"), "Win Clang-cl strips /MDd");
            ctx.expect(has_flag(p.opts.defines, "_DISABLE_STL_ANNOTATION"),
                       "Win Clang-cl defines _DISABLE_STL_ANNOTATION");
            ctx.expect(has_flag(p.opts.flags, "/Oy-"), "Win Clang-cl uses /Oy-");
            ctx.expect(!has_flag(p.opts.flags, "-fno-omit-frame-pointer"),
                       "Win Clang-cl omits GNU -fno-omit-frame-pointer");
            ctx.expect(!has_flag(p.opts.flags, "/RTC1"), "Win Clang-cl strips /RTC1");
            const bool any_leak_or_libcpp =
                std::ranges::any_of(p.opts.flags, [](const std::string& f) {
                    return f.find("leak") != std::string::npos ||
                           f.find("_LIBCPP_HARDENING_MODE") != std::string::npos;
                });
            ctx.expect(!any_leak_or_libcpp,
                       "Win Clang-cl omits -fsanitize=leak and _LIBCPP_HARDENING_MODE");
        }

        auto cl_static = base;
        cl_static.profile = BuildProfile::Debug;
        cl_static.crt = "static";
        cl_static.flags.push_back("/MTd");
        const auto cl_static_passes =
            build_irim_passes(cl_static, IrimMode::StrictAsanUbsan, "clang-cl", true);
        ctx.expect_eq(cl_static_passes.size(), std::size_t{1},
                      "Win Clang-cl static CRT emits 1 pass");
        if (cl_static_passes.size() == 1) {
            const auto& p = cl_static_passes[0];
            ctx.expect_eq(p.opts.crt, std::string("static"),
                          "Win Clang-cl preserves static CRT selection");
            ctx.expect(has_flag(p.opts.flags, "/MT"), "Win Clang-cl static CRT injects /MT");
            ctx.expect(!has_flag(p.opts.flags, "/MTd"), "Win Clang-cl static CRT strips /MTd");
        }

        const auto notes =
            argo::build::irim_skip_notes(IrimMode::StrictAsanUbsan, "clang-cl", true);
        ctx.expect(!notes.empty() && notes[0].find("LSan") != std::string::npos,
                   "Win Clang-cl StrictAsanUbsan note mentions LSan");
    }

    return ctx.summary();
}
