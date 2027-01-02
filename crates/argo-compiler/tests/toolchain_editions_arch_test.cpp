import std;
import argo.test;
import argo.test.support;
import argo.toolchain.test_support;
import argo.fs;
import argo.process;
import argo.process.native;
import argo.toolchain;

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

    auto tmp = argo::test::TempDir::create("toolchain_editions_arch");
    ctx.expect(tmp.has_value(), "TempDir created for toolchain_editions_arch");
    if (!tmp) {
        return ctx.summary();
    }

    const ClangToolchain tc = argo::test::make_fake_clang_toolchain();
    const auto debug_opts = CompileOptions::for_profile(BuildProfile::Debug);
    const auto release_opts = CompileOptions::for_profile(BuildProfile::Release);
    const std::array<ModuleMapping, 1> std_only{ModuleMapping{"std", "/cache/std.pcm"}};

    // 16. Issue #12: Hybrid CPU native-arch canonicalization
    {
        // 16a. select_representative_cpus_from_cpuinfo & extract_divergent_cpuinfo_flags
        ctx.expect(argo::toolchain::select_representative_cpus_from_cpuinfo("").empty(),
                   "empty cpuinfo returns 0 representative CPUs");
        ctx.expect(argo::toolchain::extract_divergent_cpuinfo_flags("").empty(),
                   "empty cpuinfo returns 0 divergent flags");

        constexpr std::string_view kHomogeneousCpuInfo =
            "processor\t: 0\n"
            "flags\t\t: fpu sse sse2 avx2 fma\n\n"
            "processor\t: 1\n"
            "flags\t\t: fpu sse sse2 avx2 fma\n";
        const auto homo_cpus =
            argo::toolchain::select_representative_cpus_from_cpuinfo(kHomogeneousCpuInfo);
        ctx.expect_eq(homo_cpus.size(), std::size_t{1}, "homogeneous cpuinfo picks 1 CPU");
        if (homo_cpus.size() == 1) {
            ctx.expect_eq(homo_cpus[0], 0, "homogeneous representative CPU is 0");
        }
        ctx.expect(argo::toolchain::extract_divergent_cpuinfo_flags(kHomogeneousCpuInfo).empty(),
                   "homogeneous cpuinfo has 0 divergent flags");

        constexpr std::string_view kHybridX86CpuInfo =
            "processor\t: 0\n"
            "flags\t\t: fpu sse sse2 avx2 fma wbnoinvd\n\n"
            "processor\t: 1\n"
            "flags\t\t: fpu sse sse2 avx2 fma wbnoinvd\n\n"
            "processor\t: 14\n"
            "flags\t\t: fpu sse sse2 avx2 fma\n\n"
            "processor\t: 15\n"
            "flags\t\t: fpu sse sse2 avx2 fma\n";
        const auto hybrid_cpus =
            argo::toolchain::select_representative_cpus_from_cpuinfo(kHybridX86CpuInfo);
        ctx.expect_eq(hybrid_cpus.size(), std::size_t{2}, "hybrid x86 cpuinfo picks 2 clusters");
        if (hybrid_cpus.size() == 2) {
            ctx.expect_eq(hybrid_cpus[0], 0, "first hybrid cluster representative is CPU 0");
            ctx.expect_eq(hybrid_cpus[1], 14, "second hybrid cluster representative is CPU 14");
        }
        const auto div_flags =
            argo::toolchain::extract_divergent_cpuinfo_flags(kHybridX86CpuInfo);
        ctx.expect_eq(div_flags.size(), std::size_t{1}, "hybrid x86 cpuinfo has 1 divergent flag");
        if (div_flags.size() == 1) {
            ctx.expect_eq(div_flags[0], std::string("wbnoinvd"),
                          "divergent cpuinfo flag is wbnoinvd");
        }

        constexpr std::string_view kBigLittleArmCpuInfo =
            "processor\t: 0\n"
            "Features\t: fp asimd aes pmull\n"
            "CPU part\t: 0xd05\n\n"
            "processor\t: 4\n"
            "Features\t: fp asimd aes pmull\n"
            "CPU part\t: 0xd0b\n";
        const auto arm_cpus =
            argo::toolchain::select_representative_cpus_from_cpuinfo(kBigLittleArmCpuInfo);
        ctx.expect_eq(arm_cpus.size(), std::size_t{2},
                      "ARM64 big.LITTLE cpuinfo distinguishes CPU part clusters");
        if (arm_cpus.size() == 2) {
            ctx.expect_eq(arm_cpus[0], 0, "ARM64 cluster 0 representative is CPU 0");
            ctx.expect_eq(arm_cpus[1], 4, "ARM64 cluster 1 representative is CPU 4");
        }

        // 16b. parse_clang_native_probe & hybrid cluster feature intersection
        constexpr std::string_view kClangProbeCpu0 =
            "Ubuntu clang version 21.1.8\n"
            " \"/usr/lib/llvm-21/bin/clang\" \"-cc1\" \"-triple\" \"x86_64-pc-linux-gnu\" "
            "\"-target-cpu\" \"arrowlake\" \"-target-feature\" \"+avx2\" "
            "\"-target-feature\" \"+wbnoinvd\" \"-target-feature\" \"-avx512f\"\n";
        constexpr std::string_view kClangProbeCpu14 =
            "Ubuntu clang version 21.1.8\n"
            " \"/usr/lib/llvm-21/bin/clang\" \"-cc1\" \"-triple\" \"x86_64-pc-linux-gnu\" "
            "\"-target-cpu\" \"arrowlake\" \"-target-feature\" \"+avx2\" "
            "\"-target-feature\" \"-wbnoinvd\" \"-target-feature\" \"-avx512f\"\n";
        constexpr std::string_view kClangProbeMtune =
            " \"/usr/lib/llvm-21/bin/clang\" \"-cc1\" \"-target-cpu\" \"x86-64\" "
            "\"-tune-cpu\" \"arrowlake\"\n";

        ctx.expect(!argo::toolchain::parse_clang_native_probe("").has_value(),
                   "parse_clang_native_probe returns nullopt on empty input");
        const auto p0 = argo::toolchain::parse_clang_native_probe(kClangProbeCpu0);
        const auto p14 = argo::toolchain::parse_clang_native_probe(kClangProbeCpu14);
        const auto ptune = argo::toolchain::parse_clang_native_probe(kClangProbeMtune);
        ctx.expect(p0.has_value() && p14.has_value() && ptune.has_value(),
                   "parse_clang_native_probe parses CPU0, CPU14, and -mtune=native");
        if (p0 && p14 && ptune) {
            ctx.expect_eq(p0->target_cpu, std::string("arrowlake"), "CPU0 target_cpu is arrowlake");
            ctx.expect_eq(p0->features.size(), std::size_t{3}, "CPU0 parsed 3 features");
            ctx.expect_eq(ptune->tune_cpu, std::string("arrowlake"),
                          "-mtune=native parsed tune_cpu arrowlake");

            const std::array<argo::toolchain::NativeProbeResult, 2> both_fwd{*p0, *p14};
            const std::array<argo::toolchain::NativeProbeResult, 2> both_rev{*p14, *p0};
            const auto canon_fwd =
                argo::toolchain::compute_canonical_clang_native_flags(both_fwd, "-march=native");
            const auto canon_rev =
                argo::toolchain::compute_canonical_clang_native_flags(both_rev, "-march=native");
            ctx.expect(canon_fwd == canon_rev,
                       "canonical Clang flags are independent of probe order");
            ctx.expect_eq(canon_fwd.size(), std::size_t{2},
                          "hybrid intersection emits -march=<cpu> and -mno-wbnoinvd");
            if (canon_fwd.size() == 2) {
                ctx.expect_eq(canon_fwd[0], std::string("-march=arrowlake"),
                              "canonical replaces -march=native with -march=arrowlake");
                ctx.expect_eq(canon_fwd[1], std::string("-mno-wbnoinvd"),
                              "canonical explicitly disables divergent wbnoinvd");
            }
            ctx.expect(!has_arg(canon_fwd, "-march=native"),
                       "canonical flags remove raw -march=native");

            const auto canon_mcpu =
                argo::toolchain::compute_canonical_clang_native_flags(both_fwd, "-mcpu=native");
            ctx.expect_eq(canon_mcpu.size(), std::size_t{2}, "-mcpu=native canonical count");
            if (canon_mcpu.size() == 2) {
                ctx.expect_eq(canon_mcpu[0], std::string("-mcpu=arrowlake"),
                              "-mcpu=native maps to -mcpu=arrowlake");
                ctx.expect_eq(canon_mcpu[1], std::string("-mno-wbnoinvd"),
                              "-mcpu=native disables divergent wbnoinvd");
            }

            const std::array<argo::toolchain::NativeProbeResult, 1> tune_only{*ptune};
            const auto canon_tune =
                argo::toolchain::compute_canonical_clang_native_flags(tune_only, "-mtune=native");
            ctx.expect_eq(canon_tune.size(), std::size_t{1},
                          "-mtune=native emits single -mtune=<cpu> flag");
            if (canon_tune.size() == 1) {
                ctx.expect_eq(canon_tune[0], std::string("-mtune=arrowlake"),
                              "-mtune=native resolves to -mtune=arrowlake (not x86-64)");
            }

            // Single-core pinned probe + cpuinfo divergent flag yields identical canonical flags
            const std::array<argo::toolchain::NativeProbeResult, 1> p0_only{*p0};
            const std::array<argo::toolchain::NativeProbeResult, 1> p14_only{*p14};
            const auto canon_pinned_0 = argo::toolchain::compute_canonical_clang_native_flags(
                p0_only, "-march=native", div_flags);
            const auto canon_pinned_14 = argo::toolchain::compute_canonical_clang_native_flags(
                p14_only, "-march=native", div_flags);
            ctx.expect(canon_pinned_0 == canon_fwd && canon_pinned_14 == canon_fwd,
                       "single-cluster pinned probes + cpuinfo diff converge to identical flags");

            // Non-driver LLVM feature fallback emits -Xclang -target-feature -Xclang -<feat>
            argo::toolchain::NativeProbeResult apx_on{"arrowlake", "", {{"egpr", true}}};
            argo::toolchain::NativeProbeResult apx_off{"arrowlake", "", {{"egpr", false}}};
            const std::array<argo::toolchain::NativeProbeResult, 2> apx_pair{apx_on, apx_off};
            const auto canon_apx =
                argo::toolchain::compute_canonical_clang_native_flags(apx_pair, "-march=native");
            ctx.expect_eq(canon_apx.size(), std::size_t{5},
                          "non-driver LLVM feature uses -Xclang -target-feature fallback");
            if (canon_apx.size() == 5) {
                ctx.expect_eq(canon_apx[1], std::string("-Xclang"), "fallback[1] is -Xclang");
                ctx.expect_eq(canon_apx[2], std::string("-target-feature"),
                              "fallback[2] is -target-feature");
                ctx.expect_eq(canon_apx[3], std::string("-Xclang"), "fallback[3] is -Xclang");
                ctx.expect_eq(canon_apx[4], std::string("-egpr"), "fallback[4] is -egpr");
            }
        }

        // 16c. parse_gcc_native_probe & compute_canonical_gcc_native_flags
        constexpr std::string_view kGccProbeCpu0 =
            " /usr/libexec/gcc/x86_64-linux-gnu/15/cc1plus -quiet /dev/null "
            "\"-march=arrowlake\" -mavx2 -mwbnoinvd -mno-avx512f "
            "--param \"l1-cache-size=48\" \"-mtune=arrowlake\"\n";
        constexpr std::string_view kGccProbeCpu14 =
            " /usr/libexec/gcc/x86_64-linux-gnu/15/cc1plus -quiet /dev/null "
            "\"-march=arrowlake\" -mavx2 -mno-wbnoinvd -mno-avx512f "
            "--param \"l1-cache-size=32\" \"-mtune=arrowlake\"\n";
        const auto gp0 = argo::toolchain::parse_gcc_native_probe(kGccProbeCpu0);
        const auto gp14 = argo::toolchain::parse_gcc_native_probe(kGccProbeCpu14);
        ctx.expect(gp0.has_value() && gp14.has_value(),
                   "parse_gcc_native_probe parses GCC cc1plus lines");
        if (gp0 && gp14) {
            const std::array<argo::toolchain::NativeProbeResult, 2> gboth{*gp0, *gp14};
            const auto gcanon =
                argo::toolchain::compute_canonical_gcc_native_flags(gboth, "-march=native");
            ctx.expect_eq(gcanon.size(), std::size_t{2}, "GCC canonical has 2 flags");
            if (gcanon.size() == 2) {
                ctx.expect_eq(gcanon[0], std::string("-march=arrowlake"),
                              "GCC canonical target CPU is -march=arrowlake");
                ctx.expect_eq(gcanon[1], std::string("-mno-wbnoinvd"),
                              "GCC canonical disables divergent -mno-wbnoinvd");
            }
            const auto gtune =
                argo::toolchain::compute_canonical_gcc_native_flags(gboth, "-mtune=native");
            ctx.expect_eq(gtune.size(), std::size_t{1}, "GCC -mtune=native emits 1 flag");
            if (gtune.size() == 1) {
                ctx.expect_eq(gtune[0], std::string("-mtune=arrowlake"),
                              "GCC -mtune=native resolves to -mtune=arrowlake");
            }
        }

        // 16d. std_fingerprint & compile_pcm_to_obj distinguish +wbnoinvd vs -mno-wbnoinvd
        ctx.expect(argo::toolchain::detail::is_pcm_compat_flag("-mno-wbnoinvd"),
                   "is_pcm_compat_flag accepts -mno-wbnoinvd");
        ctx.expect(argo::toolchain::detail::is_pcm_codegen_flag("-mno-wbnoinvd"),
                   "is_pcm_codegen_flag accepts -mno-wbnoinvd");
        ctx.expect(argo::toolchain::detail::is_pcm_compat_flag("-mwbnoinvd"),
                   "is_pcm_compat_flag accepts -mwbnoinvd");

        auto opts_plus_wb = release_opts;
        opts_plus_wb.flags = {"-march=arrowlake", "-mwbnoinvd"};
        auto opts_minus_wb = release_opts;
        opts_minus_wb.flags = {"-march=arrowlake", "-mno-wbnoinvd"};
        ctx.expect(tc.std_fingerprint(opts_plus_wb) != tc.std_fingerprint(opts_minus_wb),
                   "std_fingerprint distinguishes -mwbnoinvd from -mno-wbnoinvd");

        auto opts_xclang_plus = release_opts;
        opts_xclang_plus.flags = {"-march=arrowlake", "-Xclang", "-target-feature", "-Xclang",
                                  "+wbnoinvd"};
        auto opts_xclang_minus = release_opts;
        opts_xclang_minus.flags = {"-march=arrowlake", "-Xclang", "-target-feature", "-Xclang",
                                   "-wbnoinvd"};
        ctx.expect(tc.std_fingerprint(opts_xclang_plus) != tc.std_fingerprint(opts_xclang_minus),
                   "std_fingerprint distinguishes -Xclang -target-feature +wbnoinvd vs -wbnoinvd");

        {
            FakeProcessRunner pcm_obj_fake;
            ctx.expect(tc.compile_pcm_to_obj("pcm/u.pcm", "obj/u.o", std_only, opts_minus_wb,
                                             pcm_obj_fake)
                           .has_value(),
                       "compile_pcm_to_obj succeeds with -mno-wbnoinvd");
            ctx.expect(tc.compile_pcm_to_obj("pcm/u.pcm", "obj/u.o", std_only, opts_xclang_minus,
                                             pcm_obj_fake)
                           .has_value(),
                       "compile_pcm_to_obj succeeds with -Xclang -target-feature");
            if (pcm_obj_fake.recorded.size() == 2) {
                ctx.expect(has_arg(pcm_obj_fake.recorded[0].args, "-mno-wbnoinvd"),
                           "compile_pcm_to_obj forwards -mno-wbnoinvd");
                ctx.expect(has_arg_pair(pcm_obj_fake.recorded[1].args, "-Xclang", "-wbnoinvd"),
                           "compile_pcm_to_obj forwards -Xclang -target-feature -Xclang -wbnoinvd");
            }
        }

        // 16e. canonicalize_native_arch_options: fast path + in-process caching + fallback
        {
            FakeProcessRunner fast_fake;
            auto no_native_opts = release_opts;
            no_native_opts.flags = {"-Wall", "-fno-math-errno"};
            const auto fast_res = argo::toolchain::canonicalize_native_arch_options(
                no_native_opts, tc, fast_fake);
            ctx.expect(fast_res.has_value(), "fast path canonicalize succeeds");
            ctx.expect_eq(fast_fake.recorded.size(), std::size_t{0},
                          "fast path executes 0 subprocesses when no native flag is present");

            class MockNativeProbeRunner final : public argo::process::ProcessRunner {
              public:
                std::size_t calls = 0;

                [[nodiscard]] std::expected<argo::process::ProcessResult, std::string>
                run(const argo::process::CommandSpec& spec) override {
                    ++calls;
                    // Return +wbnoinvd on the first affinity/call and -wbnoinvd on any second.
                    const bool is_second =
                        spec.cpu_affinity.has_value() && *spec.cpu_affinity != "0";
                    const std::string feat = is_second ? "-wbnoinvd" : "+wbnoinvd";
                    return argo::process::ProcessResult{
                        0,
                        " \"/usr/bin/clang\" \"-cc1\" \"-target-cpu\" \"arrowlake\" "
                        "\"-target-feature\" \"+avx2\" \"-target-feature\" \"" +
                            feat + "\"\n",
                    };
                }
            };

            const ClangToolchain mock_tc(ClangConfig{"mock-clang-native-cache-test",
                                                     "/usr/lib/llvm-21/share/libc++/v1/std.cppm",
                                                     "", false});
            argo::toolchain::detail::clear_native_arch_cache();
            MockNativeProbeRunner probe_mock;
            auto native_opts = release_opts;
            native_opts.flags = {"-Wall", "-march=native", "-fno-math-errno"};

            const auto res1 =
                argo::toolchain::canonicalize_native_arch_options(native_opts, mock_tc, probe_mock);
            ctx.expect(res1.has_value(), "mocked canonicalize_native_arch_options succeeds");
            const std::size_t calls_after_first = probe_mock.calls;
            ctx.expect(calls_after_first >= 1, "first canonicalize invokes compiler -### probe");
            if (res1) {
                ctx.expect(!has_arg(res1->flags, "-march=native"),
                           "canonicalize removes raw -march=native");
                ctx.expect(has_arg(res1->flags, "-march=arrowlake"),
                           "canonicalize inserts -march=arrowlake");
                ctx.expect(has_arg(res1->flags, "-Wall") &&
                               has_arg(res1->flags, "-fno-math-errno"),
                           "canonicalize preserves surrounding flags");
            }

            // Second invocation MUST hit the in-process cache with 0 extra subprocesses!
            const auto res2 =
                argo::toolchain::canonicalize_native_arch_options(native_opts, mock_tc, probe_mock);
            ctx.expect(res2.has_value(), "cached canonicalize_native_arch_options succeeds");
            ctx.expect_eq(probe_mock.calls, calls_after_first,
                          "in-process cache avoids repeat compiler -### probes");
            if (res1 && res2) {
                ctx.expect(res1->flags == res2->flags,
                           "cached canonicalize returns identical flags");
            }

            // Empty/non-capturing runner falls back gracefully to original -march=native
            argo::toolchain::detail::clear_native_arch_cache();
            FakeProcessRunner empty_fake;
            const auto fb_res =
                argo::toolchain::canonicalize_native_arch_options(native_opts, mock_tc, empty_fake);
            ctx.expect(fb_res.has_value(), "empty probe runner falls back without error");
            if (fb_res) {
                ctx.expect(has_arg(fb_res->flags, "-march=native"),
                           "empty probe fallback preserves raw -march=native");
            }
            argo::toolchain::detail::clear_native_arch_cache();
        }
    }

    // 17. Multi-edition C++ standards (c++11 .. c++26): helpers, fingerprints, flags,
    //     empty ModuleMapping filtering, ensure_std_module guard, and real-Clang checks
    {
        // 17a. cxx_std_flag, cxx_standard_supports_modules, cxx_standard_supports_import_std
        CompileOptions def_ed_opts;
        ctx.expect_eq(def_ed_opts.cxx_standard, std::string("c++23"),
                      "CompileOptions::cxx_standard defaults to c++23");
        ctx.expect_eq(argo::toolchain::cxx_std_flag(def_ed_opts), std::string("-std=c++23"),
                      "cxx_std_flag default is -std=c++23");

        CompileOptions empty_ed_opts = def_ed_opts;
        empty_ed_opts.cxx_standard.clear();
        ctx.expect_eq(argo::toolchain::cxx_std_flag(empty_ed_opts), std::string("-std=c++23"),
                      "cxx_std_flag empty falls back to -std=c++23");

        for (const std::string_view std_name :
             {"c++11", "c++14", "c++17", "c++20", "c++23", "c++26"}) {
            CompileOptions ed_opts = debug_opts;
            ed_opts.cxx_standard = std::string(std_name);
            ctx.expect_eq(argo::toolchain::cxx_std_flag(ed_opts),
                          std::format("-std={}", std_name),
                          std::format("cxx_std_flag formats {}", std_name));
        }

        // cxx_standard_supports_modules
        for (const std::string_view s : {"", "c++20", "c++23", "c++26", "c++2a", "c++2b", "c++2c",
                                         "gnu++20", "gnu++23", "gnu++26"}) {
            ctx.expect(argo::toolchain::cxx_standard_supports_modules(s),
                       std::format("cxx_standard_supports_modules('{}') is true", s));
        }
        for (const std::string_view s :
             {"c++11", "c++14", "c++17", "gnu++11", "gnu++14", "gnu++17", "c++98"}) {
            ctx.expect(!argo::toolchain::cxx_standard_supports_modules(s),
                       std::format("cxx_standard_supports_modules('{}') is false", s));
        }

        // cxx_standard_supports_import_std
        for (const std::string_view s :
             {"", "c++23", "c++26", "c++2b", "c++2c", "gnu++23", "gnu++26"}) {
            ctx.expect(argo::toolchain::cxx_standard_supports_import_std(s),
                       std::format("cxx_standard_supports_import_std('{}') is true", s));
        }
        for (const std::string_view s :
             {"c++20", "c++2a", "gnu++20", "c++17", "c++14", "c++11", "gnu++17"}) {
            ctx.expect(!argo::toolchain::cxx_standard_supports_import_std(s),
                       std::format("cxx_standard_supports_import_std('{}') is false", s));
        }

        // 17b. Fingerprints distinguish standards (and empty matches c++23)
        auto opts_11 = debug_opts;
        opts_11.cxx_standard = "c++11";
        auto opts_17 = debug_opts;
        opts_17.cxx_standard = "c++17";
        auto opts_20 = debug_opts;
        opts_20.cxx_standard = "c++20";
        auto opts_26 = debug_opts;
        opts_26.cxx_standard = "c++26";

        ctx.expect_eq(tc.std_fingerprint(empty_ed_opts), tc.std_fingerprint(debug_opts),
                      "empty cxx_standard matches default c++23 std_fingerprint");
        ctx.expect(tc.std_fingerprint(opts_26) != tc.std_fingerprint(debug_opts),
                   "Clang std_fingerprint distinguishes c++23 from c++26");
        ctx.expect(tc.fingerprint(opts_17) != tc.fingerprint(debug_opts),
                   "Clang fingerprint distinguishes c++17 from c++23");
        ctx.expect(tc.fingerprint(opts_20) != tc.fingerprint(opts_26),
                   "Clang fingerprint distinguishes c++20 from c++26");

        // 17c. Compile args emit configured -std= and skip empty ModuleMapping entries
        const std::array<ModuleMapping, 2> empty_mappings{
            ModuleMapping{"std", {}},
            ModuleMapping{"", "/cache/unused.pcm"},
        };

        const auto args_11 =
            tc.source_compile_args("src/a.cpp", "obj/a.o", empty_mappings, opts_11);
        ctx.expect(has_arg(args_11, "-std=c++11"), "c++11 source_compile_args emits -std=c++11");
        ctx.expect(!has_arg_prefix(args_11, "-fmodule-file="),
                   "c++11 source_compile_args skips empty ModuleMapping entries");

        const auto args_17 = tc.source_compile_args("src/a.cpp", "obj/a.o", {}, opts_17);
        ctx.expect(has_arg(args_17, "-std=c++17"), "c++17 source_compile_args emits -std=c++17");
        ctx.expect(!has_arg_prefix(args_17, "-fmodule-file="),
                   "c++17 source_compile_args with empty modules emits zero -fmodule-file=");

        const auto args_20_mod =
            tc.module_compile_args("src/m.cppm", "pcm/m.pcm", empty_mappings, opts_20);
        ctx.expect(has_arg(args_20_mod, "-std=c++20"),
                   "c++20 module_compile_args emits -std=c++20");
        ctx.expect(!has_arg_prefix(args_20_mod, "-fmodule-file="),
                   "c++20 module_compile_args skips empty ModuleMapping");

        const auto args_26 = tc.source_compile_args("src/a.cpp", "obj/a.o", std_only, opts_26);
        ctx.expect(has_arg(args_26, "-std=c++26"), "c++26 source_compile_args emits -std=c++26");
        ctx.expect(has_arg(args_26, "-fmodule-file=std=/cache/std.pcm"),
                   "c++26 source_compile_args keeps non-empty ModuleMapping");

        FakeProcessRunner ed_fake;
        ctx.expect(tc.check_source("src/a.cpp", empty_mappings, opts_17, ed_fake).has_value(),
                   "Clang check_source succeeds for c++17 with empty ModuleMapping");
        ctx.expect(tc.build_module_combined("src/m.cppm", "pcm/m.pcm", "obj/m.o", empty_mappings,
                                            opts_20, ed_fake)
                       .has_value(),
                   "Clang build_module_combined succeeds for c++20");
        ctx.expect(tc.ensure_std_module(tmp->path() / "std_26_mock", opts_26, ed_fake).has_value(),
                   "Clang ensure_std_module succeeds for c++26");
        ctx.expect_eq(ed_fake.recorded.size(), std::size_t{3}, "3 multi-edition commands recorded");
        if (ed_fake.recorded.size() == 3) {
            ctx.expect(has_arg(ed_fake.recorded[0].args, "-std=c++17"),
                       "check_source passes -std=c++17");
            ctx.expect(!has_arg_prefix(ed_fake.recorded[0].args, "-fmodule-file="),
                       "check_source skips empty ModuleMapping");
            ctx.expect(has_arg(ed_fake.recorded[1].args, "-std=c++20"),
                       "build_module_combined passes -std=c++20");
            ctx.expect(has_arg(ed_fake.recorded[2].args, "-std=c++26"),
                       "ensure_std_module passes -std=c++26 for c++26");
        }

        // 17d. ensure_std_module rejects standards < C++23 with 0 subprocess invocations
        FakeProcessRunner rej_fake;
        ctx.expect(
            !tc.ensure_std_module(tmp->path() / "std_rej_17", opts_17, rej_fake).has_value(),
            "Clang ensure_std_module rejects c++17");
        ctx.expect(
            !tc.ensure_std_module(tmp->path() / "std_rej_20", opts_20, rej_fake).has_value(),
            "Clang ensure_std_module rejects c++20");
        ctx.expect_eq(rej_fake.recorded.size(), std::size_t{0},
                      "rejected ensure_std_module runs 0 subprocesses");

        // 17e. Real-Clang E2E: plain C++17 .cpp (empty modules) and C++26 std.pcm + import std
        if (const auto discovered = argo::toolchain::discover_clang_config()) {
            auto real_cfg = *discovered;
            real_cfg.use_global_std_cache = false;
            const ClangToolchain real_tc(real_cfg);
            argo::process::NativeProcessRunner real_runner;

            const auto ed_dir = tmp->path() / "real_clang_editions";
            ctx.expect(argo::fs::create_directories(ed_dir).has_value(),
                       "create real multi-edition dir");

            // Plain C++17 translation unit with empty modules
            const auto cpp17_src = ed_dir / "plain17.cpp";
            const auto cpp17_obj = ed_dir / ("plain17" + std::string(real_tc.object_extension()));
            const auto cpp17_exe = ed_dir / ("plain17" + std::string(real_tc.exe_extension()));
            ctx.expect(argo::fs::write_text_file(
                           cpp17_src,
                           "#include <optional>\n"
                           "#if __cplusplus != 201703L\n"
                           "#error expected C++17\n"
                           "#endif\n"
                           "int main() { std::optional<int> v = 42; return *v == 42 ? 0 : 1; }\n")
                           .has_value(),
                       "write plain17.cpp");
            ctx.expect(real_tc.compile_source(cpp17_src, cpp17_obj, {}, opts_17, real_runner)
                           .has_value(),
                       "real Clang compiles plain C++17 .cpp with empty modules");
            const std::array<std::filesystem::path, 1> objs17{cpp17_obj};
            ctx.expect(real_tc.link_executable(objs17, cpp17_exe, opts_17, real_runner).has_value(),
                       "real Clang links plain C++17 binary");
            const auto run17 = real_runner.run(
                argo::process::CommandSpec{{cpp17_exe.string()}, std::nullopt, true});
            ctx.expect(run17.has_value() && run17->exit_code == 0,
                       "real Clang plain C++17 binary runs and exits 0");

            // Real C++26 std.pcm + import std; binary
            const auto std26_dir = ed_dir / "std26";
            const auto std26_paths = real_tc.ensure_std_module(std26_dir, opts_26, real_runner);
            ctx.expect(std26_paths.has_value(),
                       "real Clang ensure_std_module builds std.pcm under c++26");
            if (std26_paths) {
                const auto cpp26_src = ed_dir / "app26.cpp";
                const auto cpp26_obj =
                    ed_dir / ("app26" + std::string(real_tc.object_extension()));
                const auto cpp26_exe = ed_dir / ("app26" + std::string(real_tc.exe_extension()));
                ctx.expect(argo::fs::write_text_file(
                               cpp26_src,
                               "import std;\n"
                               "#if __cplusplus <= 202302L\n"
                               "#error expected C++26\n"
                               "#endif\n"
                               "int main() { return std::string_view(\"26\").size() == 2 ? 0 : 1; }\n")
                               .has_value(),
                           "write app26.cpp");
                const std::array<ModuleMapping, 1> std26_dep{
                    ModuleMapping{"std", std26_paths->pcm}};
                ctx.expect(
                    real_tc.compile_source(cpp26_src, cpp26_obj, std26_dep, opts_26, real_runner)
                        .has_value(),
                    "real Clang compiles C++26 import std; source");
                const std::array<std::filesystem::path, 2> objs26{cpp26_obj, std26_paths->obj};
                ctx.expect(
                    real_tc.link_executable(objs26, cpp26_exe, opts_26, real_runner).has_value(),
                    "real Clang links C++26 binary");
                const auto run26 = real_runner.run(
                    argo::process::CommandSpec{{cpp26_exe.string()}, std::nullopt, true});
                ctx.expect(run26.has_value() && run26->exit_code == 0,
                           "real Clang C++26 import std; binary runs and exits 0");
            }
        }
    }

    return ctx.summary();
}
