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

    return ctx.summary();
}
