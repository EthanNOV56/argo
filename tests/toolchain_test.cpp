import std;
import argo.cas;
import argo.test;
import argo.fs;
import argo.process;
import argo.process.native;
import argo.toolchain;
import argo.toolchain.vs_env;
import argo.toolchain.msvc;
import argo.toolchain.clang_cl;

namespace {

// Mock ProcessRunner for fast, deterministic unit tests without invoking clang.
class FakeProcessRunner final : public argo::process::ProcessRunner {
  public:
    int next_exit_code = 0;
    std::vector<argo::process::CommandSpec> recorded;

    [[nodiscard]] std::expected<argo::process::ProcessResult, std::string>
    run(const argo::process::CommandSpec& spec) override {
        recorded.push_back(spec);
        return argo::process::ProcessResult{next_exit_code, {}};
    }
};

[[nodiscard]] bool has_arg(const std::vector<std::string>& args, std::string_view target) {
    return std::ranges::find(args, target) != args.end();
}

[[nodiscard]] bool has_arg_prefix(const std::vector<std::string>& args, std::string_view prefix) {
    return std::ranges::any_of(args,
                               [prefix](const std::string& a) { return a.starts_with(prefix); });
}

[[nodiscard]] bool has_arg_pair(const std::vector<std::string>& args, std::string_view first,
                                std::string_view second) {
    for (std::size_t i = 0; i + 1 < args.size(); ++i) {
        if (args[i] == first && args[i + 1] == second) {
            return true;
        }
    }
    return false;
}

class CapturingProcessRunner final : public argo::process::ProcessRunner {
  public:
    argo::process::NativeProcessRunner inner;
    std::vector<std::string> outputs;

    [[nodiscard]] std::expected<argo::process::ProcessResult, std::string>
    run(const argo::process::CommandSpec& spec) override {
        auto res = inner.run(spec);
        if (res) {
            outputs.push_back(res->output);
        }
        return res;
    }
};

} // namespace

int main() {
    argo::test::Context ctx;
    using argo::toolchain::BuildProfile;
    using argo::toolchain::ClangConfig;
    using argo::toolchain::ClangToolchain;
    using argo::toolchain::CompileOptions;
    using argo::toolchain::ModuleMapping;

    auto tmp = argo::test::TempDir::create("toolchain");
    ctx.expect(tmp.has_value(), "TempDir created for toolchain_test");
    if (!tmp) {
        return ctx.summary();
    }

    const ClangConfig cfg{"clang++-21", "/usr/lib/llvm-21/share/libc++/v1/std.cppm", "", false};
    const ClangToolchain tc(cfg);
    const auto debug_opts = CompileOptions::for_profile(BuildProfile::Debug);
    const auto release_opts = CompileOptions::for_profile(BuildProfile::Release);
    const std::array<ModuleMapping, 1> std_only{ModuleMapping{"std", "/cache/std.pcm"}};

    // 0. FNV-1a 64-bit hash & toolchain fingerprints
    {
        ctx.expect_eq(argo::toolchain::fnv1a_64(""), std::uint64_t{0xcbf29ce484222325ULL},
                      "fnv1a_64 empty string matches offset basis");
        ctx.expect_eq(argo::toolchain::fnv1a_64("foobar"), std::uint64_t{0x85944171f73967e8ULL},
                      "fnv1a_64('foobar') matches official test vector");

        const auto fp_debug = tc.fingerprint(debug_opts);
        const auto fp_release = tc.fingerprint(release_opts);
        ctx.expect_eq(fp_debug.size(), std::size_t{16}, "fingerprint is 16 hex chars");
        ctx.expect(fp_debug != fp_release, "different CompileOptions yield different fingerprints");
        ctx.expect_eq(tc.fingerprint(debug_opts), fp_debug, "fingerprint is deterministic");

        // Default Release profile defines NDEBUG, while Debug does not
        ctx.expect(has_arg(release_opts.defines, "NDEBUG"),
                   "CompileOptions::for_profile(Release) defines NDEBUG by default");
        ctx.expect(!has_arg(debug_opts.defines, "NDEBUG"),
                   "CompileOptions::for_profile(Debug) does not define NDEBUG");
        const auto rel_src_args =
            tc.source_compile_args("src/main.cpp", "target/release/main.o", std_only, release_opts);
        const auto dbg_src_args =
            tc.source_compile_args("src/main.cpp", "target/debug/main.o", std_only, debug_opts);
        ctx.expect(has_arg(rel_src_args, "-DNDEBUG"),
                   "Release compile args include -DNDEBUG by default");
        ctx.expect(!has_arg(dbg_src_args, "-DNDEBUG"),
                   "Debug compile args omit -DNDEBUG by default");

        // std_fingerprint ignores warning/include/define/link flags so projects share std.pcm!
        auto warn_opts = debug_opts;
        warn_opts.flags = {"-Wall", "-Wextra"};
        warn_opts.include_dirs = {"include"};
        warn_opts.defines = {"FOO=1"};
        warn_opts.links = {"m"};
        ctx.expect_eq(tc.std_fingerprint(warn_opts), tc.std_fingerprint(debug_opts),
                      "std_fingerprint ignores non-ABI flags for cross-project sharing");

        auto asan_opts = debug_opts;
        asan_opts.flags = {"-fsanitize=address"};
        ctx.expect(tc.std_fingerprint(asan_opts) != tc.std_fingerprint(debug_opts),
                   "std_fingerprint invalidates on ABI/sanitizer flags");
    }

    // 1. ensure_std_module builds std.pcm and std.o in a SINGLE invocation when cache is missing
    {
        FakeProcessRunner fake;
        const auto std_dir = tmp->path() / "std_cache";
        const auto res = tc.ensure_std_module(std_dir, debug_opts, fake);
        ctx.expect(res.has_value(), "ensure_std_module succeeds");
        ctx.expect_eq(fake.recorded.size(), std::size_t{1},
                      "ensure_std_module runs 1 combined command (Reduced BMI + obj)");

        if (res && fake.recorded.size() == 1) {
            ctx.expect_eq(res->pcm.string(), (std_dir / "std.pcm").string(), "std.pcm path");
            ctx.expect_eq(res->obj.string(), (std_dir / "std.o").string(), "std.o path");

            const auto& cmd = fake.recorded[0].args;
            ctx.expect(has_arg(cmd, "clang++-21"), "uses configured compiler");
            ctx.expect(has_arg(cmd, "-std=c++23"), "passes -std=c++23");
            ctx.expect(has_arg(cmd, "-stdlib=libc++"), "passes -stdlib=libc++");
            ctx.expect(has_arg(cmd, "-O0"), "Debug profile passes -O0");
            ctx.expect(has_arg(cmd, "-g"), "Debug profile passes -g");
            ctx.expect(has_arg(cmd, "-fmodules-reduced-bmi"), "passes -fmodules-reduced-bmi");
            ctx.expect(has_arg(cmd, "-c"), "passes -c for combined obj codegen");
            ctx.expect(has_arg(cmd, "c++-module"), "passes -x c++-module");
            ctx.expect(has_arg(cmd, "-Wno-reserved-module-identifier"),
                       "passes -Wno-reserved-module-identifier");
            ctx.expect(has_arg(cmd, "-I/usr/lib/llvm-21/share/libc++/v1"),
                       "passes -I<std.cppm parent>");
        }
    }

    // 2. ensure_std_module skips commands if std.pcm, std.o, and matching .fingerprint exist
    {
        FakeProcessRunner fake;
        const auto cached_dir = tmp->path() / "pre_cached";
        ctx.expect(argo::fs::create_directories(cached_dir).has_value(), "create cache dir");
        ctx.expect(argo::fs::write_text_file(cached_dir / "std.pcm", "fake").has_value(),
                   "seed fake std.pcm");
        ctx.expect(argo::fs::write_text_file(cached_dir / "std.o", "fake").has_value(),
                   "seed fake std.o");
        ctx.expect(
            argo::fs::write_text_file(cached_dir / ".fingerprint", tc.std_fingerprint(release_opts))
                .has_value(),
            "seed matching std .fingerprint");

        const auto res = tc.ensure_std_module(cached_dir, release_opts, fake);
        ctx.expect(res.has_value(), "cached ensure_std_module succeeds");
        ctx.expect_eq(fake.recorded.size(), std::size_t{0},
                      "cached ensure_std_module invokes 0 commands");

        const auto res_changed = tc.ensure_std_module(cached_dir, debug_opts, fake);
        ctx.expect(res_changed.has_value(), "changed opts ensure_std_module succeeds");
        ctx.expect_eq(fake.recorded.size(), std::size_t{1},
                      "mismatched std fingerprint rebuilds std.pcm + std.o in 1 command");
    }

    // 3. precompile_module, compile_pcm_to_obj, and build_module_combined
    {
        FakeProcessRunner fake;
        const std::array<ModuleMapping, 2> deps{
            ModuleMapping{"std", "/cache/std.pcm"},
            ModuleMapping{"math", "/cache/math.pcm"},
        };

        const auto pcm_res = tc.precompile_module("src/greet.cppm", "target/debug/pcm/greet.pcm",
                                                  deps, debug_opts, fake);
        ctx.expect(pcm_res.has_value(), "precompile_module succeeds");

        const auto obj_res = tc.compile_pcm_to_obj(
            "target/debug/pcm/greet.pcm", "target/debug/obj/greet.o", deps, debug_opts, fake);
        ctx.expect(obj_res.has_value(), "compile_pcm_to_obj succeeds");

        const auto comb_res =
            tc.build_module_combined("src/leaf.cppm", "target/debug/pcm/leaf.pcm",
                                     "target/debug/obj/leaf.o", deps, debug_opts, fake);
        ctx.expect(comb_res.has_value(), "build_module_combined succeeds");

        ctx.expect_eq(fake.recorded.size(), std::size_t{3}, "3 module commands recorded");
        if (fake.recorded.size() == 3) {
            const auto& pcm_cmd = fake.recorded[0].args;
            ctx.expect(has_arg(pcm_cmd, "--precompile"), "precompile_module passes --precompile");
            ctx.expect(has_arg(pcm_cmd, "-fmodule-file=std=/cache/std.pcm"),
                       "precompile_module forwards std pcm");
            ctx.expect(has_arg(pcm_cmd, "-fmodule-file=math=/cache/math.pcm"),
                       "precompile_module forwards math pcm");

            const auto& obj_cmd = fake.recorded[1].args;
            ctx.expect(has_arg(obj_cmd, "-c"), "compile_pcm_to_obj passes -c");
            ctx.expect(!has_arg(obj_cmd, "-stdlib=libc++"),
                       "compile_pcm_to_obj omits -stdlib=libc++");
            ctx.expect(has_arg(obj_cmd, "-fmodule-file=math=/cache/math.pcm"),
                       "compile_pcm_to_obj forwards imported module pcms");

            const auto& comb_cmd = fake.recorded[2].args;
            ctx.expect(has_arg(comb_cmd, "-fmodules-reduced-bmi"),
                       "build_module_combined passes -fmodules-reduced-bmi");
            ctx.expect(has_arg(comb_cmd, "-c"), "build_module_combined passes -c");
            ctx.expect(has_arg(comb_cmd, "c++-module"),
                       "build_module_combined passes -x c++-module");
        }
    }

    // 4. compile_source passes -fmodule-file=std=<pcm> and custom opt/debug flags
    {
        FakeProcessRunner fake;
        CompileOptions custom_opts = CompileOptions::for_profile(BuildProfile::Release);
        custom_opts.opt_level = 2;
        custom_opts.debug = true;
        const auto res =
            tc.compile_source("src/main.cpp", "target/release/main.o", std_only, custom_opts, fake);
        ctx.expect(res.has_value(), "compile_source succeeds");
        ctx.expect_eq(fake.recorded.size(), std::size_t{1}, "compile_source runs 1 command");
        if (fake.recorded.size() == 1) {
            const auto& cmd = fake.recorded[0].args;
            ctx.expect(has_arg(cmd, "-O2"), "passes custom -O2");
            ctx.expect(has_arg(cmd, "-g"), "passes -g when debug == true");
            ctx.expect(has_arg(cmd, "-DNDEBUG"), "Release base passes -DNDEBUG");
            ctx.expect(has_arg(cmd, "-fmodule-file=std=/cache/std.pcm"),
                       "passes -fmodule-file=std=<pcm>");
            ctx.expect(has_arg(cmd, "-c"), "passes -c");
            ctx.expect(has_arg(cmd, "src/main.cpp"), "passes source path");
            ctx.expect(has_arg(cmd, "target/release/main.o"), "passes output obj path");
        }
    }

    // 5. check_source passes -fsyntax-only and no -c / -o
    {
        FakeProcessRunner fake;
        const auto res = tc.check_source("src/main.cpp", std_only, debug_opts, fake);
        ctx.expect(res.has_value(), "check_source succeeds");
        ctx.expect_eq(fake.recorded.size(), std::size_t{1}, "check_source runs 1 command");
        if (fake.recorded.size() == 1) {
            const auto& cmd = fake.recorded[0].args;
            ctx.expect(has_arg(cmd, "-fsyntax-only"), "check_source passes -fsyntax-only");
            ctx.expect(has_arg(cmd, "-fmodule-file=std=/cache/std.pcm"),
                       "check_source passes -fmodule-file=std=<pcm>");
            ctx.expect(has_arg(cmd, "src/main.cpp"), "check_source passes source path");
            ctx.expect(!has_arg(cmd, "-c"), "check_source omits -c");
            ctx.expect(!has_arg(cmd, "-o"), "check_source omits -o");
        }
    }

    // 6. link_executable passes all objects, optional fast linker, and rejects empty list
    {
        FakeProcessRunner fake;
        const std::vector<std::filesystem::path> empty_objs;
        ctx.expect(
            !tc.link_executable(empty_objs, "target/debug/app", debug_opts, fake).has_value(),
            "link_executable rejects empty object list");

        const std::vector<std::filesystem::path> objs = {"target/debug/main.o", "/cache/std.o"};
        const auto res = tc.link_executable(objs, "target/debug/app", release_opts, fake);
        ctx.expect(res.has_value(), "link_executable succeeds");
        ctx.expect_eq(fake.recorded.size(), std::size_t{1}, "link_executable runs 1 command");
        if (fake.recorded.size() == 1) {
            const auto& cmd = fake.recorded[0].args;
            ctx.expect(has_arg(cmd, "-stdlib=libc++"), "link passes -stdlib=libc++");
            ctx.expect(!has_arg(cmd, "-g"), "Release link omits -g when debug == false");
            ctx.expect(has_arg(cmd, "target/debug/main.o"), "link includes main.o");
            ctx.expect(has_arg(cmd, "/cache/std.o"), "link includes std.o");
            ctx.expect(has_arg(cmd, "target/debug/app"), "link includes output exe");
        }

        const ClangToolchain lld_tc(
            ClangConfig{"clang++-21", "/usr/lib/llvm-21/share/libc++/v1/std.cppm", "lld", false});
        ctx.expect(lld_tc.fingerprint(release_opts) != tc.fingerprint(release_opts),
                   "configured fast linker changes toolchain fingerprint");
        FakeProcessRunner lld_fake;
        ctx.expect(
            lld_tc.link_executable(objs, "target/debug/app", release_opts, lld_fake).has_value(),
            "link_executable with lld succeeds");
        if (lld_fake.recorded.size() == 1) {
            ctx.expect(has_arg(lld_fake.recorded[0].args, "-fuse-ld=lld"),
                       "fast linker passes -fuse-ld=lld");
        }
    }

    // 7. archive_static_lib invokes thin archive `ar rcsT <archive> <objs...>` and rejects empty
    {
        FakeProcessRunner fake;
        const std::vector<std::filesystem::path> empty_objs;
        ctx.expect(
            !tc.archive_static_lib(empty_objs, "target/debug/deps/libfoo.a", fake).has_value(),
            "archive_static_lib rejects empty object list");

        const std::vector<std::filesystem::path> objs = {"target/debug/deps/foo/obj/a.o",
                                                         "target/debug/deps/foo/obj/b.o"};
        const auto res = tc.archive_static_lib(objs, "target/debug/deps/libfoo.a", fake);
        ctx.expect(res.has_value(), "archive_static_lib succeeds");
        ctx.expect_eq(fake.recorded.size(), std::size_t{1}, "archive_static_lib runs 1 command");
        if (fake.recorded.size() == 1) {
            const auto& cmd = fake.recorded[0].args;
            ctx.expect_eq(cmd.size(), std::size_t{5}, "ar command has 5 tokens");
            if (cmd.size() == 5) {
                ctx.expect_eq(cmd[0], std::string("ar"), "invokes ar");
                ctx.expect_eq(cmd[1], std::string("rcsT"), "passes thin-archive rcsT flags");
                ctx.expect_eq(cmd[2], std::string("target/debug/deps/libfoo.a"),
                              "passes output archive path");
                ctx.expect_eq(cmd[3], std::string("target/debug/deps/foo/obj/a.o"),
                              "includes first object");
                ctx.expect_eq(cmd[4], std::string("target/debug/deps/foo/obj/b.o"),
                              "includes second object");
            }
        }
    }

    // 8. Non-zero compiler exit code propagates as std::unexpected
    {
        FakeProcessRunner fake;
        fake.next_exit_code = 1;
        const auto res =
            tc.compile_source("src/main.cpp", "target/debug/main.o", std_only, debug_opts, fake);
        ctx.expect(!res.has_value(), "non-zero compiler exit code fails compile_source");
    }

    // 9. Custom flags, includes, defines, links, and fingerprint invalidation
    {
        auto custom_opts = debug_opts;
        custom_opts.flags = {"-Wall", "-fsanitize=address"};
        custom_opts.include_dirs = {"include"};
        custom_opts.defines = {"FOO=1"};
        custom_opts.links = {"m", "-Wl,--as-needed"};

        ctx.expect(tc.fingerprint(custom_opts) != tc.fingerprint(debug_opts),
                   "custom flags change toolchain fingerprint");

        const auto src_args =
            tc.source_compile_args("src/main.cpp", "target/debug/main.o", std_only, custom_opts);
        const auto has_arg = [](const std::vector<std::string>& v, std::string_view needle) {
            return std::ranges::find(v, needle) != v.end();
        };
        ctx.expect(has_arg(src_args, "-Wall"), "source args include -Wall");
        ctx.expect(has_arg(src_args, "-fsanitize=address"), "source args include -fsanitize");
        ctx.expect(has_arg(src_args, "-Iinclude"), "source args include -Iinclude");
        ctx.expect(has_arg(src_args, "-DFOO=1"), "source args include -DFOO=1");

        FakeProcessRunner fake;
        const std::vector<std::filesystem::path> objs = {"target/debug/main.o"};
        ctx.expect(tc.link_executable(objs, "target/debug/app", custom_opts, fake).has_value(),
                   "link_executable succeeds with custom links/sanitizers");
        if (fake.recorded.size() == 1) {
            const auto& lcmd = fake.recorded[0].args;
            ctx.expect(has_arg(lcmd, "-fsanitize=address"), "link args include -fsanitize");
            ctx.expect(has_arg(lcmd, "-lm"), "link args prefix bare lib with -l");
            ctx.expect(has_arg(lcmd, "-Wl,--as-needed"), "link args preserve -Wl, flag");
            ctx.expect(!has_arg(lcmd, "-Wall"), "link args omit compile-only warning flags");
        }
    }

    // 10. module_extension, link_dirs, target_triple, and compiler wrapper
    {
        ctx.expect_eq(tc.module_extension(), std::string_view(".pcm"),
                      "ClangToolchain::module_extension() returns .pcm");

        // link_dirs emits -L<dir> at link time and changes fingerprint (not std_fingerprint)
        auto ld_opts = debug_opts;
        ld_opts.link_dirs = {"/opt/custom/lib", "-L/usr/local/lib"};
        ld_opts.links = {"z"};
        ctx.expect(tc.fingerprint(ld_opts) != tc.fingerprint(debug_opts),
                   "link_dirs changes toolchain fingerprint");
        ctx.expect_eq(tc.std_fingerprint(ld_opts), tc.std_fingerprint(debug_opts),
                      "link_dirs does not invalidate std_fingerprint");

        FakeProcessRunner ld_fake;
        const std::vector<std::filesystem::path> objs = {"target/debug/main.o"};
        ctx.expect(tc.link_executable(objs, "target/debug/app", ld_opts, ld_fake).has_value(),
                   "link_executable succeeds with link_dirs");
        if (ld_fake.recorded.size() == 1) {
            const auto& cmd = ld_fake.recorded[0].args;
            ctx.expect(has_arg(cmd, "-L/opt/custom/lib"), "link prefixes bare link_dir with -L");
            ctx.expect(has_arg(cmd, "-L/usr/local/lib"), "link preserves existing -L prefix");
            ctx.expect(has_arg(cmd, "-lz"), "link emits -lz alongside -L");
        }

        // target_triple emits --target=<triple> on compile & link and hashes into both fingerprints
        auto cross_opts = debug_opts;
        cross_opts.target_triple = "aarch64-linux-gnu";
        ctx.expect(tc.fingerprint(cross_opts) != tc.fingerprint(debug_opts),
                   "target_triple changes toolchain fingerprint");
        ctx.expect(tc.std_fingerprint(cross_opts) != tc.std_fingerprint(debug_opts),
                   "target_triple changes std_fingerprint");

        FakeProcessRunner cross_fake;
        const auto cross_std_dir = tmp->path() / "cross_std";
        ctx.expect(tc.ensure_std_module(cross_std_dir, cross_opts, cross_fake).has_value(),
                   "ensure_std_module succeeds with target_triple");
        ctx.expect(tc.compile_source("src/main.cpp", "target/aarch64/main.o", std_only, cross_opts,
                                     cross_fake)
                       .has_value(),
                   "compile_source succeeds with target_triple");
        ctx.expect(
            tc.link_executable(objs, "target/aarch64/app", cross_opts, cross_fake).has_value(),
            "link_executable succeeds with target_triple");
        ctx.expect_eq(cross_fake.recorded.size(), std::size_t{3}, "3 cross commands recorded");
        if (cross_fake.recorded.size() == 3) {
            ctx.expect(has_arg(cross_fake.recorded[0].args, "--target=aarch64-linux-gnu"),
                       "std build passes --target=<triple>");
            ctx.expect(has_arg(cross_fake.recorded[1].args, "--target=aarch64-linux-gnu"),
                       "compile_source passes --target=<triple>");
            ctx.expect(has_arg(cross_fake.recorded[2].args, "--target=aarch64-linux-gnu"),
                       "link_executable passes --target=<triple>");
        }

        // wrapper prepends argv[0] on compile invocations ONLY, NEVER on link or ar
        auto wrap_opts = debug_opts;
        wrap_opts.wrapper = "sccache";
        ctx.expect_eq(tc.fingerprint(wrap_opts), tc.fingerprint(debug_opts),
                      "compiler wrapper does not invalidate fingerprint");

        // compdb args stay wrapper-free so clangd/clang-tidy see the real compiler
        const auto compdb_args =
            tc.source_compile_args("src/main.cpp", "target/debug/main.o", std_only, wrap_opts);
        ctx.expect(!compdb_args.empty() && compdb_args[0] == "clang++-21",
                   "source_compile_args omits wrapper for compdb cleanliness");

        FakeProcessRunner wrap_fake;
        ctx.expect(
            tc.compile_source("src/main.cpp", "target/debug/main.o", std_only, wrap_opts, wrap_fake)
                .has_value(),
            "compile_source with wrapper succeeds");
        ctx.expect(tc.precompile_module("src/a.cppm", "target/debug/pcm/a.pcm", std_only, wrap_opts,
                                        wrap_fake)
                       .has_value(),
                   "precompile_module with wrapper succeeds");
        ctx.expect(tc.build_module_combined("src/b.cppm", "target/debug/pcm/b.pcm",
                                            "target/debug/obj/b.o", std_only, wrap_opts, wrap_fake)
                       .has_value(),
                   "build_module_combined with wrapper succeeds");
        ctx.expect(tc.check_source("src/main.cpp", std_only, wrap_opts, wrap_fake).has_value(),
                   "check_source with wrapper succeeds");
        ctx.expect(tc.link_executable(objs, "target/debug/app", wrap_opts, wrap_fake).has_value(),
                   "link_executable with wrapper succeeds");
        ctx.expect(tc.archive_static_lib(objs, "target/debug/liba.a", wrap_fake).has_value(),
                   "archive_static_lib succeeds");

        ctx.expect_eq(wrap_fake.recorded.size(), std::size_t{6}, "6 wrapped/unwrapped commands");
        if (wrap_fake.recorded.size() == 6) {
            ctx.expect_eq(wrap_fake.recorded[0].args[0], std::string("sccache"),
                          "compile_source prepends wrapper");
            ctx.expect_eq(wrap_fake.recorded[0].args[1], std::string("clang++-21"),
                          "compile_source compiler follows wrapper");
            ctx.expect_eq(wrap_fake.recorded[1].args[0], std::string("sccache"),
                          "precompile_module prepends wrapper");
            ctx.expect_eq(wrap_fake.recorded[2].args[0], std::string("sccache"),
                          "build_module_combined prepends wrapper");
            ctx.expect_eq(wrap_fake.recorded[3].args[0], std::string("sccache"),
                          "check_source prepends wrapper");
            ctx.expect_eq(wrap_fake.recorded[4].args[0], std::string("clang++-21"),
                          "link_executable NEVER prepends wrapper");
            ctx.expect_eq(wrap_fake.recorded[5].args[0], std::string("ar"),
                          "archive_static_lib NEVER prepends wrapper");
        }
    }

    // 11. v0.4/v0.5 extensions: pic, lto, pgo, compile_c_source, link_shared_lib,
    //     archive_standalone_lib, and merge_pgo_profiles
    {
        // 11a. pic, lto, pgo_generate, pgo_use flags + fingerprint sensitivity
        auto pic_opts = release_opts;
        pic_opts.pic = true;
        ctx.expect(tc.fingerprint(pic_opts) != tc.fingerprint(release_opts),
                   "pic invalidates fingerprint");
        ctx.expect(tc.std_fingerprint(pic_opts) != tc.std_fingerprint(release_opts),
                   "pic invalidates std_fingerprint");

        auto thin_opts = release_opts;
        thin_opts.lto = "thin";
        auto fat_opts = release_opts;
        fat_opts.lto = "fat";
        auto off_opts = release_opts;
        off_opts.lto = "off";
        ctx.expect(tc.fingerprint(thin_opts) != tc.fingerprint(release_opts),
                   "lto=thin invalidates fingerprint");
        ctx.expect(tc.fingerprint(fat_opts) != tc.fingerprint(thin_opts),
                   "lto=fat differs from lto=thin fingerprint");
        ctx.expect_eq(tc.fingerprint(off_opts), tc.fingerprint(release_opts),
                      "lto=off matches default empty lto fingerprint");
        ctx.expect(tc.std_fingerprint(thin_opts) != tc.std_fingerprint(release_opts),
                   "lto=thin invalidates std_fingerprint");

        auto pgo_gen_opts = release_opts;
        pgo_gen_opts.pgo_generate = true;
        auto pgo_use_opts = release_opts;
        pgo_use_opts.pgo_use = "/tmp/merged.profdata";
        ctx.expect(tc.fingerprint(pgo_gen_opts) != tc.fingerprint(release_opts),
                   "pgo_generate invalidates fingerprint");
        ctx.expect(tc.fingerprint(pgo_use_opts) != tc.fingerprint(release_opts),
                   "pgo_use invalidates fingerprint");
        ctx.expect(tc.fingerprint(pgo_gen_opts) != tc.fingerprint(pgo_use_opts),
                   "switching pgo_generate -> pgo_use changes fingerprint");
        ctx.expect_eq(tc.std_fingerprint(pgo_gen_opts), tc.std_fingerprint(release_opts),
                      "pgo_generate does not invalidate std_fingerprint");

        // Issue #8: Modifying pgo_use file contents or mtime at the SAME path invalidates
        // toolchain.fingerprint(opts) automatically.
        const auto prof_file = tmp->path() / "merged.profdata";
        ctx.expect(argo::fs::write_text_file(prof_file, "PROF_DATA_V1").has_value(),
                   "write initial merged.profdata");
        auto real_pgo_opts = release_opts;
        real_pgo_opts.pgo_use = prof_file;
        const auto fp_pgo_v1 = tc.fingerprint(real_pgo_opts);
        ctx.expect(fp_pgo_v1 != tc.fingerprint(pgo_gen_opts),
                   "real pgo_use fingerprint differs from pgo_generate");

        // Overwrite with same byte length at the exact same path
        ctx.expect(argo::fs::write_text_file(prof_file, "PROF_DATA_V2").has_value(),
                   "overwrite merged.profdata with different contents");
        const auto fp_pgo_v2 = tc.fingerprint(real_pgo_opts);
        ctx.expect(fp_pgo_v2 != fp_pgo_v1,
                   "modifying pgo_use file contents at same path changes fingerprint");

        // Bump mtime without changing file contents
        {
            std::error_code ec;
            const auto old_t = std::filesystem::last_write_time(prof_file, ec);
            ctx.expect(!ec, "read profdata mtime");
            std::filesystem::last_write_time(prof_file, old_t + std::chrono::seconds(5), ec);
            ctx.expect(!ec, "bump profdata mtime");
            const auto fp_pgo_v2_touched = tc.fingerprint(real_pgo_opts);
            ctx.expect(fp_pgo_v2_touched != fp_pgo_v2,
                       "modifying pgo_use file mtime at same path changes fingerprint");
        }

        // Directory-based PGO profile (GCC .gcda dir) also invalidates on content changes
        const auto gcda_dir = tmp->path() / "gcda_dir";
        ctx.expect(argo::fs::create_directories(gcda_dir).has_value(), "create gcda_dir");
        ctx.expect(argo::fs::write_text_file(gcda_dir / "a.gcda", "GCDA_1").has_value(),
                   "write a.gcda v1");
        const auto dir_tok_1 = argo::toolchain::detail::pgo_profile_fingerprint_token(gcda_dir);
        ctx.expect(argo::fs::write_text_file(gcda_dir / "a.gcda", "GCDA_2").has_value(),
                   "write a.gcda v2");
        const auto dir_tok_2 = argo::toolchain::detail::pgo_profile_fingerprint_token(gcda_dir);
        ctx.expect(dir_tok_1 != dir_tok_2,
                   "modifying file inside PGO profile directory changes fingerprint token");

        // Verify exact emitted flags on compile_source, link_executable, link_shared_lib
        auto full_opts = release_opts;
        full_opts.pic = true;
        full_opts.lto = "thin";
        full_opts.pgo_generate = true;
        full_opts.include_dirs = {"inc"};
        full_opts.defines = {"ARGO_FEATURE_SIMD=1"};
        full_opts.flags = {"-Wall", "-std=c++23", "-stdlib=libc++"};
        full_opts.link_dirs = {"/opt/lib"};
        full_opts.links = {"m"};
        full_opts.target_triple = "x86_64-linux-gnu";
        full_opts.wrapper = "sccache";

        FakeProcessRunner fake;
        ctx.expect(
            tc.compile_source("src/main.cpp", "obj/main.o", std_only, full_opts, fake).has_value(),
            "compile_source with pic+lto+pgo succeeds");
        ctx.expect(
            tc.compile_c_source("src/helper.c", "obj/helper.o", full_opts, fake, "obj/helper.d")
                .has_value(),
            "compile_c_source with pic+lto+pgo+depfile succeeds");
        const std::vector<std::filesystem::path> objs = {"obj/main.o", "obj/helper.o"};
        ctx.expect(
            tc.link_shared_lib(objs, "target/release/libdemo.so", full_opts, fake).has_value(),
            "link_shared_lib succeeds");
        ctx.expect(tc.archive_standalone_lib(objs, "target/release/libdemo.a", fake).has_value(),
                   "archive_standalone_lib succeeds");

        ctx.expect_eq(fake.recorded.size(), std::size_t{4}, "4 v0.4/v0.5 commands recorded");
        if (fake.recorded.size() == 4) {
            const auto& cpp_cmd = fake.recorded[0].args;
            ctx.expect(has_arg(cpp_cmd, "-fPIC"), "compile_source passes -fPIC");
            ctx.expect(has_arg(cpp_cmd, "-flto=thin"), "compile_source passes -flto=thin");
            ctx.expect(has_arg(cpp_cmd, "-fprofile-instr-generate"),
                       "compile_source passes -fprofile-instr-generate");

            const auto& c_cmd = fake.recorded[1].args;
            ctx.expect_eq(c_cmd[0], std::string("sccache"), "compile_c_source prepends wrapper");
            ctx.expect_eq(c_cmd[1], std::string("clang-21"),
                          "compile_c_source selects clang-21 C driver");
            ctx.expect(has_arg(c_cmd, "-std=c17"), "compile_c_source passes -std=c17");
            ctx.expect(!has_arg(c_cmd, "-std=c++23"), "compile_c_source strips -std=c++23");
            ctx.expect(!has_arg(c_cmd, "-stdlib=libc++"), "compile_c_source strips -stdlib=libc++");
            ctx.expect(has_arg(c_cmd, "-Wall"), "compile_c_source preserves -Wall");
            ctx.expect(has_arg(c_cmd, "-fPIC"), "compile_c_source passes -fPIC");
            ctx.expect(has_arg(c_cmd, "-flto=thin"), "compile_c_source passes -flto=thin");
            ctx.expect(has_arg(c_cmd, "-fprofile-instr-generate"),
                       "compile_c_source passes -fprofile-instr-generate");
            ctx.expect(has_arg(c_cmd, "--target=x86_64-linux-gnu"),
                       "compile_c_source passes --target=");
            ctx.expect(has_arg(c_cmd, "-Iinc"), "compile_c_source passes -I");
            ctx.expect(has_arg(c_cmd, "-DARGO_FEATURE_SIMD=1"), "compile_c_source passes -D");
            ctx.expect(has_arg(c_cmd, "-MMD") && has_arg(c_cmd, "-MF") &&
                           has_arg(c_cmd, "obj/helper.d"),
                       "compile_c_source passes -MMD -MF <depfile>");

            const auto& so_cmd = fake.recorded[2].args;
            ctx.expect_eq(so_cmd[0], std::string("clang++-21"),
                          "link_shared_lib NEVER prepends wrapper");
            ctx.expect(has_arg(so_cmd, "-shared"), "link_shared_lib passes -shared");
            ctx.expect(has_arg(so_cmd, "-Wl,-soname,libdemo.so"),
                       "link_shared_lib passes -Wl,-soname");
            ctx.expect(has_arg(so_cmd, "-flto=thin"), "link_shared_lib passes -flto=thin");
            ctx.expect(has_arg(so_cmd, "-fprofile-instr-generate"),
                       "link_shared_lib passes -fprofile-instr-generate");
            ctx.expect(has_arg(so_cmd, "-L/opt/lib") && has_arg(so_cmd, "-lm"),
                       "link_shared_lib passes -L and -l");

            const auto& ar_cmd = fake.recorded[3].args;
            ctx.expect_eq(ar_cmd[0], std::string("ar"), "archive_standalone_lib invokes ar");
            ctx.expect_eq(ar_cmd[1], std::string("rcs"),
                          "archive_standalone_lib uses non-thin rcs (NOT rcsT)");
        }

        // Verify fat LTO & pgo_use flags
        FakeProcessRunner pgo_fake;
        auto use_fat = release_opts;
        use_fat.lto = "fat";
        use_fat.pgo_use = "/tmp/app.profdata";
        ctx.expect(tc.compile_source("src/main.cpp", "obj/main.o", std_only, use_fat, pgo_fake)
                       .has_value(),
                   "compile_source with fat LTO + pgo_use succeeds");
        ctx.expect(tc.link_executable(objs, "target/release/app", use_fat, pgo_fake).has_value(),
                   "link_executable with fat LTO + pgo_use succeeds");
        if (pgo_fake.recorded.size() == 2) {
            ctx.expect(has_arg(pgo_fake.recorded[0].args, "-flto"), "fat LTO emits -flto");
            ctx.expect(has_arg(pgo_fake.recorded[0].args, "-fprofile-instr-use=/tmp/app.profdata"),
                       "pgo_use emits -fprofile-instr-use=");
            ctx.expect(has_arg(pgo_fake.recorded[1].args, "-flto"), "link fat LTO emits -flto");
            ctx.expect(has_arg(pgo_fake.recorded[1].args, "-fprofile-instr-use=/tmp/app.profdata"),
                       "link pgo_use emits -fprofile-instr-use=");
        }

        // Reject empty objects on link_shared_lib and archive_standalone_lib
        const std::vector<std::filesystem::path> empty_objs;
        ctx.expect(!tc.link_shared_lib(empty_objs, "libx.so", release_opts, fake).has_value(),
                   "link_shared_lib rejects empty object list");
        ctx.expect(!tc.archive_standalone_lib(empty_objs, "libx.a", fake).has_value(),
                   "archive_standalone_lib rejects empty object list");

        // 11b. merge_pgo_profiles helper (mocked runner + error paths)
        const auto pgo_dir = tmp->path() / "pgo_raw";
        ctx.expect(argo::fs::create_directories(pgo_dir).has_value(), "create pgo_raw dir");
        ctx.expect(!argo::toolchain::merge_pgo_profiles(pgo_dir, tmp->path() / "out.profdata", fake)
                        .has_value(),
                   "merge_pgo_profiles fails on empty directory");
        ctx.expect(!argo::toolchain::merge_pgo_profiles(tmp->path() / "no_such_pgo",
                                                        tmp->path() / "out.profdata", fake)
                        .has_value(),
                   "merge_pgo_profiles fails on nonexistent path");
        ctx.expect(argo::fs::write_text_file(pgo_dir / "run1.profraw", "RAW1").has_value(),
                   "write run1.profraw");
        ctx.expect(argo::fs::write_text_file(pgo_dir / "run2.profraw", "RAW2").has_value(),
                   "write run2.profraw");
        FakeProcessRunner merge_fake;
        const auto merged_out = tmp->path() / "merged" / "app.profdata";
        const auto mres = argo::toolchain::merge_pgo_profiles(pgo_dir, merged_out, merge_fake);
        ctx.expect(mres.has_value() && *mres == merged_out,
                   "merge_pgo_profiles succeeds with .profraw files");
        if (merge_fake.recorded.size() == 1) {
            const auto& mcmd = merge_fake.recorded[0].args;
            ctx.expect(has_arg(mcmd, "merge"), "merge_pgo_profiles passes 'merge'");
            ctx.expect(has_arg(mcmd, (pgo_dir / "run1.profraw").string()) &&
                           has_arg(mcmd, (pgo_dir / "run2.profraw").string()),
                       "merge_pgo_profiles passes sorted .profraw inputs");
        }
    }

    // 12. Real Clang end-to-end smoke test: `.c` C17 + `-shared` `.so` + `ar rcs` staticlib
    //     + `-flto=thin` compile/link/run
    {
        const auto discovered = argo::toolchain::discover_clang_config();
        ctx.expect(discovered.has_value(), "discover_clang_config locates local libc++ std.cppm");
        if (discovered) {
            auto real_cfg = *discovered;
            real_cfg.use_global_std_cache = false;
            const ClangToolchain real_tc(real_cfg);
            argo::process::NativeProcessRunner real_runner;

            const auto smoke = tmp->path() / "real_clang_v04_v05";
            ctx.expect(argo::fs::create_directories(smoke).has_value(), "create real smoke dir");

            const auto hdr = smoke / "c_math.h";
            const auto c_src = smoke / "c_math.c";
            const auto main_c = smoke / "driver.c";
            ctx.expect(argo::fs::write_text_file(hdr, "int c_add(int a, int b);\n").has_value(),
                       "write c_math.h");
            ctx.expect(argo::fs::write_text_file(c_src,
                                                 "#include \"c_math.h\"\n"
                                                 "int c_add(int a, int b) { return a + b; }\n")
                           .has_value(),
                       "write c_math.c");
            ctx.expect(argo::fs::write_text_file(main_c, "#include \"c_math.h\"\n"
                                                         "int main(void) {\n"
                                                         "    return c_add(19, 23) == 42 ? 0 : 1;\n"
                                                         "}\n")
                           .has_value(),
                       "write driver.c");

            // 12a. Real .c compile with -fPIC + depfile -> -shared .so + ar rcs staticlib
            auto pic_c_opts = release_opts;
            pic_c_opts.pic = true;
            pic_c_opts.include_dirs = {smoke.string()};

            const auto c_obj = smoke / ("c_math" + std::string(real_tc.object_extension()));
            const auto c_dep = smoke / "c_math.d";
            ctx.expect(
                real_tc.compile_c_source(c_src, c_obj, pic_c_opts, real_runner, c_dep).has_value(),
                "real clang compile_c_source succeeds");
            const auto dep_txt = argo::fs::read_text_file(c_dep);
            ctx.expect(dep_txt.has_value() && dep_txt->find("c_math.h") != std::string::npos,
                       "real clang emitted depfile containing c_math.h");

            const std::array<std::filesystem::path, 1> c_objs{c_obj};
            const auto so_path = smoke / real_tc.shared_lib_filename("c_math");
            ctx.expect(
                real_tc.link_shared_lib(c_objs, so_path, pic_c_opts, real_runner).has_value(),
                "real clang++ link_shared_lib produces shared library");
            const auto so_exists = argo::fs::exists(so_path);
            ctx.expect(so_exists && *so_exists, "shared library exists on disk");

            const auto a_path = smoke / real_tc.static_lib_filename("c_math_static");
            ctx.expect(real_tc.archive_standalone_lib(c_objs, a_path, real_runner).has_value(),
                       "real archiver archive_standalone_lib produces standalone archive");
            const auto a_bytes = argo::fs::read_text_file(a_path);
            ctx.expect(a_bytes.has_value() && a_bytes->starts_with("!<arch>\n"),
                       "standalone archive has !<arch> header (non-thin)");

            // 12b. Real -flto=thin compile + link + execute smoke test
            auto lto_opts = release_opts;
            lto_opts.lto = "thin";
            lto_opts.include_dirs = {smoke.string()};
            const auto c_lto_o = smoke / ("c_math_lto" + std::string(real_tc.object_extension()));
            const auto main_lto_o =
                smoke / ("driver_lto" + std::string(real_tc.object_extension()));
            const auto lto_exe = smoke / ("lto_smoke" + std::string(real_tc.exe_extension()));

            ctx.expect(real_tc.compile_c_source(c_src, c_lto_o, lto_opts, real_runner).has_value(),
                       "real clang-21 -flto=thin compile c_math.c succeeds");
            ctx.expect(
                real_tc.compile_c_source(main_c, main_lto_o, lto_opts, real_runner).has_value(),
                "real clang-21 -flto=thin compile driver.c succeeds");
            const std::array<std::filesystem::path, 2> lto_objs{main_lto_o, c_lto_o};
            ctx.expect(
                real_tc.link_executable(lto_objs, lto_exe, lto_opts, real_runner).has_value(),
                "real clang++-21 -flto=thin link_executable succeeds");
            const auto lto_run =
                real_runner.run(argo::process::CommandSpec{{lto_exe.string()}, std::nullopt, true});
            ctx.expect(lto_run.has_value() && lto_run->exit_code == 0,
                       "real -flto=thin compiled binary runs and exits 0");
        }
    }

    // 13. link_flags, third-party links formats, and run_checked command diagnostics
    {
        auto lf_opts = debug_opts;
        lf_opts.link_flags = {"-Wl,-rpath,$ORIGIN/lib", "-rdynamic"};

        ctx.expect(tc.fingerprint(lf_opts) != tc.fingerprint(debug_opts),
                   "link_flags invalidates Clang fingerprint");
        ctx.expect_eq(tc.std_fingerprint(lf_opts), tc.std_fingerprint(debug_opts),
                      "link_flags does not invalidate Clang std_fingerprint");

        const auto mod_args = tc.module_compile_args("src/a.cppm", "pcm/a.pcm", std_only, lf_opts);
        ctx.expect(!has_arg(mod_args, "-Wl,-rpath,$ORIGIN/lib") && !has_arg(mod_args, "-rdynamic"),
                   "module_compile_args omits link_flags");

        FakeProcessRunner lf_fake;
        ctx.expect(
            tc.compile_source("src/main.cpp", "obj/main.o", std_only, lf_opts, lf_fake).has_value(),
            "compile_source with link_flags succeeds");
        const std::vector<std::filesystem::path> objs = {"obj/main.o"};
        ctx.expect(tc.link_executable(objs, "target/debug/app", lf_opts, lf_fake).has_value(),
                   "link_executable with link_flags succeeds");
        ctx.expect(tc.link_shared_lib(objs, "target/debug/libapp.so", lf_opts, lf_fake).has_value(),
                   "link_shared_lib with link_flags succeeds");

        ctx.expect_eq(lf_fake.recorded.size(), std::size_t{3}, "3 link_flags commands recorded");
        if (lf_fake.recorded.size() == 3) {
            const auto& compile_cmd = lf_fake.recorded[0].args;
            ctx.expect(!has_arg(compile_cmd, "-Wl,-rpath,$ORIGIN/lib") &&
                           !has_arg(compile_cmd, "-rdynamic"),
                       "compile_source omits link_flags");

            const auto& exe_cmd = lf_fake.recorded[1].args;
            ctx.expect(has_arg(exe_cmd, "-Wl,-rpath,$ORIGIN/lib") &&
                           has_arg(exe_cmd, "-rdynamic"),
                       "link_executable passes link_flags");

            const auto& so_cmd = lf_fake.recorded[2].args;
            ctx.expect(has_arg(so_cmd, "-Wl,-rpath,$ORIGIN/lib") &&
                           has_arg(so_cmd, "-rdynamic"),
                       "link_shared_lib passes link_flags");
        }

        // Third-party links formatting
        auto links_opts = debug_opts;
        links_opts.link_dirs = {"/opt/ctp/lib"};
        links_opts.links = {
            ":thostmduserapi_se.so",
            "dylib=:thostmduserapi_se.so",
            "thostmduserapi_se.so",
            "libfoo.so.1",
            "/opt/ctp/thostmduserapi_se.so",
            "static=myarchive",
            "static=:custom.a",
            "pthread",
        };
        FakeProcessRunner links_fake;
        ctx.expect(tc.link_executable(objs, "target/debug/ctp_app", links_opts, links_fake)
                       .has_value(),
                   "link_executable with third-party links succeeds");
        if (links_fake.recorded.size() == 1) {
            const auto& cmd = links_fake.recorded[0].args;
            ctx.expect_eq(std::ranges::count(cmd, std::string("-l:thostmduserapi_se.so")),
                          std::ptrdiff_t{3},
                          "colon, dylib=colon, and bare .so all emit -l:thostmduserapi_se.so");
            ctx.expect(has_arg(cmd, "-l:libfoo.so.1"), "versioned .so.1 emits -l:libfoo.so.1");
            ctx.expect(has_arg(cmd, "/opt/ctp/thostmduserapi_se.so"),
                       "path library emitted verbatim");
            ctx.expect(has_arg(cmd, "-l:libmyarchive.a"),
                       "static=myarchive emits -l:libmyarchive.a");
            ctx.expect(has_arg(cmd, "-l:custom.a"), "static=:custom.a emits -l:custom.a");
            ctx.expect(has_arg(cmd, "-lpthread"), "bare pthread emits -lpthread");
        }

        // Failing link_executable includes formatted command in error string
        FakeProcessRunner fail_fake;
        fail_fake.next_exit_code = 1;
        auto fail_opts = debug_opts;
        fail_opts.link_dirs = {"/opt/ctp/lib"};
        fail_opts.links = {"pthread", ":thostmduserapi_se.so"};
        const auto fail_res = tc.link_executable(objs, "target/debug/fail_app", fail_opts, fail_fake);
        ctx.expect(!fail_res.has_value(), "failing link_executable returns unexpected");
        if (!fail_res) {
            ctx.expect(fail_res.error().find("command:") != std::string::npos,
                       "link error includes 'command:'");
            ctx.expect(fail_res.error().find("-L/opt/ctp/lib") != std::string::npos,
                       "link error includes -L dir");
            ctx.expect(fail_res.error().find("-lpthread") != std::string::npos,
                       "link error includes -lpthread");
            ctx.expect(fail_res.error().find("-l:thostmduserapi_se.so") != std::string::npos,
                       "link error includes -l:thostmduserapi_se.so");
        }
    }

    // 14. Issue #9: PCM-compatibility flags in std_fingerprint, ensure_std_module,
    //     compile_pcm_to_obj, and real Clang 21 E2E (`import std;` with -march=native -fno-math-errno)
    {
        const auto base_std_fp = tc.std_fingerprint(release_opts);
        const std::array<std::string_view, 11> pcm_flags = {
            "-fno-math-errno",
            "-ffast-math",
            "-fno-exceptions",
            "-fno-rtti",
            "-march=native",
            "-ffp-contract=fast",
            "-fsigned-char",
            "-mavx2",
            "-D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_FAST",
            "-D_GLIBCXX_DEBUG",
            "-D_GLIBCXX_ASSERTIONS",
        };
        for (const auto flag : pcm_flags) {
            auto opts = release_opts;
            opts.flags = {std::string(flag)};
            ctx.expect(tc.std_fingerprint(opts) != base_std_fp,
                       std::format("Clang std_fingerprint invalidates on {}", flag));
        }

        auto combined_opts = release_opts;
        combined_opts.flags = {
            "-Wall",
            "-march=native",
            "-fno-math-errno",
            "-ffast-math",
            "-fno-exceptions",
            "-fno-rtti",
            "-fsanitize=address",
            "-fno-omit-frame-pointer",
            "-D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_FAST",
        };

        FakeProcessRunner fake;
        const auto std_dir = tmp->path() / "std_pcm_compat";
        ctx.expect(tc.ensure_std_module(std_dir, combined_opts, fake).has_value(),
                   "ensure_std_module succeeds with PCM-compat flags");
        ctx.expect(tc.compile_pcm_to_obj("pcm/u.pcm", "obj/u.o", std_only, combined_opts, fake)
                       .has_value(),
                   "compile_pcm_to_obj succeeds with PCM-compat flags");
        ctx.expect_eq(fake.recorded.size(), std::size_t{2}, "2 PCM-compat commands recorded");
        if (fake.recorded.size() == 2) {
            const auto& std_cmd = fake.recorded[0].args;
            ctx.expect(has_arg(std_cmd, "-march=native"), "ensure_std_module passes -march=native");
            ctx.expect(has_arg(std_cmd, "-fno-math-errno"),
                       "ensure_std_module passes -fno-math-errno");
            ctx.expect(has_arg(std_cmd, "-ffast-math"), "ensure_std_module passes -ffast-math");
            ctx.expect(has_arg(std_cmd, "-fno-exceptions"),
                       "ensure_std_module passes -fno-exceptions");
            ctx.expect(has_arg(std_cmd, "-fno-rtti"), "ensure_std_module passes -fno-rtti");
            ctx.expect(has_arg(std_cmd, "-D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_FAST"),
                       "ensure_std_module passes -D_LIBCPP_HARDENING_MODE*");
            ctx.expect(!has_arg(std_cmd, "-Wall"),
                       "ensure_std_module omits non-PCM warning flags like -Wall");

            const auto& obj_cmd = fake.recorded[1].args;
            ctx.expect(has_arg(obj_cmd, "-march=native"),
                       "compile_pcm_to_obj passes -march=native");
            ctx.expect(has_arg(obj_cmd, "-fno-math-errno"),
                       "compile_pcm_to_obj passes -fno-math-errno");
            ctx.expect(has_arg(obj_cmd, "-ffast-math"), "compile_pcm_to_obj passes -ffast-math");
            ctx.expect(has_arg(obj_cmd, "-fsanitize=address"),
                       "compile_pcm_to_obj passes -fsanitize=address");
            ctx.expect(has_arg(obj_cmd, "-fno-omit-frame-pointer"),
                       "compile_pcm_to_obj passes -fno-omit-frame-pointer");
            ctx.expect(!has_arg(obj_cmd, "-D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_FAST"),
                       "compile_pcm_to_obj omits preprocessor -D* flags on .pcm input");
            ctx.expect(!has_arg(obj_cmd, "-Wall"), "compile_pcm_to_obj omits -Wall");
        }

        // Real Clang 21 E2E: build std.pcm + consumer `.cpp` doing `import std;`
        // with `-O3 -march=native -fno-math-errno` -> ZERO config-mismatch errors and ZERO warnings
        if (const auto discovered = argo::toolchain::discover_clang_config()) {
            auto real_cfg = *discovered;
            real_cfg.use_global_std_cache = false;
            const ClangToolchain real_tc(real_cfg);
            CapturingProcessRunner cap_runner;

            const auto e2e_dir = tmp->path() / "real_clang_pcm_flags_e2e";
            const auto e2e_std_dir = e2e_dir / "std";
            ctx.expect(argo::fs::create_directories(e2e_dir).has_value(),
                       "create real PCM flags E2E dir");

            CompileOptions pcm_opts = CompileOptions::for_profile(BuildProfile::Release);
            pcm_opts.opt_level = 3;
            pcm_opts.flags = {"-march=native", "-fno-math-errno"};
            {
                argo::process::NativeProcessRunner probe_runner;
                const auto canon = argo::toolchain::canonicalize_native_arch_options(
                    pcm_opts, real_tc, probe_runner);
                ctx.expect(canon.has_value(),
                           "canonicalize_native_arch_options succeeds for real Clang");
                if (canon) {
                    pcm_opts = *canon;
                }
            }

            const auto std_paths = real_tc.ensure_std_module(e2e_std_dir, pcm_opts, cap_runner);
            ctx.expect(std_paths.has_value(),
                       "real Clang ensure_std_module with -O3 -march=native -fno-math-errno "
                       "succeeds");
            if (std_paths) {
                ctx.expect(!cap_runner.outputs.empty() && cap_runner.outputs.back().empty(),
                           "real Clang ensure_std_module produces ZERO warnings");

                const auto consumer_cpp = e2e_dir / "consumer.cpp";
                const auto consumer_o =
                    e2e_dir / ("consumer" + std::string(real_tc.object_extension()));
                const auto consumer_exe =
                    e2e_dir / ("consumer" + std::string(real_tc.exe_extension()));
                ctx.expect(argo::fs::write_text_file(
                               consumer_cpp,
                               "import std;\n"
                               "int main() {\n"
                               "    return std::sqrt(16.0) == 4.0 ? 0 : 1;\n"
                               "}\n")
                               .has_value(),
                           "write import std consumer.cpp");

                const std::array<ModuleMapping, 1> std_dep{ModuleMapping{"std", std_paths->pcm}};
                const auto comp_res = real_tc.compile_source(consumer_cpp, consumer_o, std_dep,
                                                             pcm_opts, cap_runner);
                ctx.expect(comp_res.has_value(),
                           "real Clang compile_source(import std;) with -O3 -march=native "
                           "-fno-math-errno has ZERO -Wmodule-file-config-mismatch errors");
                ctx.expect(cap_runner.outputs.size() >= 2 && cap_runner.outputs.back().empty(),
                           "real Clang compile_source produces ZERO warnings");

                const std::array<std::filesystem::path, 2> link_objs{consumer_o, std_paths->obj};
                ctx.expect(
                    real_tc.link_executable(link_objs, consumer_exe, pcm_opts, cap_runner)
                        .has_value(),
                    "real Clang link_executable with -march=native -fno-math-errno succeeds");

                const auto run_res = cap_runner.inner.run(argo::process::CommandSpec{
                    {consumer_exe.string()}, std::nullopt, /*capture_output=*/true});
                ctx.expect(run_res.has_value() && run_res->exit_code == 0,
                           "real Clang import std binary runs and exits 0");

                // Also verify user module .cppm -> .pcm -> .o with codegen + -D hardening flag
                // produces ZERO unused-argument warnings on compile_pcm_to_obj
                auto harden_opts = pcm_opts;
                harden_opts.flags.push_back("-D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_FAST");
                const auto harden_std =
                    real_tc.ensure_std_module(e2e_dir / "std_harden", harden_opts, cap_runner);
                ctx.expect(harden_std.has_value(),
                           "real Clang ensure_std_module with hardening define succeeds");
                if (harden_std) {
                    const auto u_cppm = e2e_dir / "u.cppm";
                    const auto u_pcm = e2e_dir / "u.pcm";
                    const auto u_o = e2e_dir / "u.o";
                    ctx.expect(argo::fs::write_text_file(
                                   u_cppm,
                                   "export module u;\n"
                                   "import std;\n"
                                   "export double root4() { return std::sqrt(16.0); }\n")
                                   .has_value(),
                               "write u.cppm");
                    const std::array<ModuleMapping, 1> h_dep{
                        ModuleMapping{"std", harden_std->pcm}};
                    ctx.expect(real_tc.precompile_module(u_cppm, u_pcm, h_dep, harden_opts,
                                                         cap_runner)
                                   .has_value(),
                               "real Clang precompile_module with hardening + PCM flags succeeds");
                    const std::size_t before_obj_idx = cap_runner.outputs.size();
                    ctx.expect(real_tc.compile_pcm_to_obj(u_pcm, u_o, h_dep, harden_opts,
                                                          cap_runner)
                                   .has_value(),
                               "real Clang compile_pcm_to_obj succeeds");
                    ctx.expect(cap_runner.outputs.size() > before_obj_idx &&
                                   cap_runner.outputs.back().empty(),
                               "real Clang compile_pcm_to_obj produces ZERO warnings");
                }
            }
        }
    }

    // 15. Issue #10.3: CompileOptions::system_include_dirs -> `-isystem <dir>` + fingerprint
    {
        auto sys_opts = debug_opts;
        sys_opts.system_include_dirs = {"/third_party/include", "", "/opt/sdk/inc"};

        auto reg_opts = debug_opts;
        reg_opts.include_dirs = {"/third_party/include", "/opt/sdk/inc"};

        ctx.expect(tc.fingerprint(sys_opts) != tc.fingerprint(debug_opts),
                   "Clang fingerprint invalidates on system_include_dirs");
        ctx.expect(tc.fingerprint(sys_opts) != tc.fingerprint(reg_opts),
                   "Clang fingerprint distinguishes system_include_dirs from include_dirs");
        ctx.expect_eq(tc.std_fingerprint(sys_opts), tc.std_fingerprint(debug_opts),
                      "Clang std_fingerprint ignores system_include_dirs");

        const auto src_args =
            tc.source_compile_args("src/main.cpp", "obj/main.o", std_only, sys_opts);
        const auto mod_args =
            tc.module_compile_args("src/a.cppm", "pcm/a.pcm", std_only, sys_opts);
        const auto c_args = tc.c_source_compile_args("src/c.c", "obj/c.o", sys_opts);

        ctx.expect(has_arg_pair(src_args, "-isystem", "/third_party/include") &&
                       has_arg_pair(src_args, "-isystem", "/opt/sdk/inc"),
                   "Clang source_compile_args emits -isystem <dir>");
        ctx.expect(!has_arg_pair(src_args, "-isystem", ""),
                   "Clang source_compile_args skips empty system_include_dirs entries");
        ctx.expect(has_arg_pair(mod_args, "-isystem", "/third_party/include") &&
                       has_arg_pair(mod_args, "-isystem", "/opt/sdk/inc"),
                   "Clang module_compile_args emits -isystem <dir>");
        ctx.expect(has_arg_pair(c_args, "-isystem", "/third_party/include") &&
                       has_arg_pair(c_args, "-isystem", "/opt/sdk/inc"),
                   "Clang c_source_compile_args emits -isystem <dir>");

        FakeProcessRunner sys_fake;
        ctx.expect(tc.build_module_combined("src/b.cppm", "pcm/b.pcm", "obj/b.o", std_only,
                                            sys_opts, sys_fake)
                       .has_value(),
                   "Clang build_module_combined with system_include_dirs succeeds");
        ctx.expect(tc.check_source("src/main.cpp", std_only, sys_opts, sys_fake).has_value(),
                   "Clang check_source with system_include_dirs succeeds");
        if (sys_fake.recorded.size() == 2) {
            ctx.expect(has_arg_pair(sys_fake.recorded[0].args, "-isystem", "/third_party/include"),
                       "Clang build_module_combined emits -isystem <dir>");
            ctx.expect(has_arg_pair(sys_fake.recorded[1].args, "-isystem", "/third_party/include"),
                       "Clang check_source emits -isystem <dir>");
        }
    }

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

            const auto& dll = msvc_fake.recorded[5].args;
            ctx.expect(has_arg(dll, "/DLL") && has_arg_prefix(dll, "/IMPLIB:"),
                       "MSVC link_shared_lib passes /DLL and /IMPLIB:");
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
            sample_env.std_ixx = R"(C:\VS\modules\std.ixx)";
            sample_env.install_dir = R"(C:\VS)";
            sample_env.msvc_version = "14.50.35717";
            sample_env.env_overrides = parsed_env;

            const auto cache_file = tmp->path() / "vs_cache" / (k1 + ".json");
            ctx.expect(argo::toolchain::save_vs_env_cache(cache_file, sample_env).has_value(),
                       "save_vs_env_cache writes snapshot JSON atomically");
            const auto loaded = argo::toolchain::load_vs_env_cache(cache_file);
            ctx.expect(loaded.has_value(), "load_vs_env_cache reloads snapshot JSON");
            if (loaded) {
                ctx.expect_eq(loaded->cl_exe.string(), sample_env.cl_exe.string(),
                              "cached cl_exe matches");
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

            class CountingLiveRunner final : public argo::process::ProcessRunner {
              public:
                argo::process::NativeProcessRunner inner;
                std::size_t cmd_calls = 0;

                [[nodiscard]] std::expected<argo::process::ProcessResult, std::string>
                run(const argo::process::CommandSpec& spec) override {
                    if (!spec.args.empty() && spec.args[0] == "cmd.exe") {
                        ++cmd_calls;
                    }
                    return inner.run(spec);
                }
            };

            const auto vs_cache_dir = tmp->path() / "live_vs_env_cache";
            argo::toolchain::clear_vs_env_memory_cache();
            CountingLiveRunner count_runner;
            const auto cold_vs = argo::toolchain::discover_vs_env(
                count_runner, vs_cache_dir, "amd64", /*allow_fast_path=*/false);
            ctx.expect(cold_vs.has_value(), "live cold discover_vs_env (vcvarsall) succeeds");
            ctx.expect_eq(count_runner.cmd_calls, std::size_t{1},
                          "cold discover_vs_env invokes vcvarsall.bat exactly once");
            if (cold_vs) {
                ctx.expect(cold_vs->env_overrides.contains("INCLUDE") &&
                               cold_vs->env_overrides.contains("LIB"),
                           "cold discover_vs_env captures INCLUDE and LIB overrides");
            }

            // Clear in-process memory cache -> second call MUST hit disk JSON with 0 cmd.exe calls!
            argo::toolchain::clear_vs_env_memory_cache();
            const auto warm_vs = argo::toolchain::discover_vs_env(
                count_runner, vs_cache_dir, "amd64", /*allow_fast_path=*/false);
            ctx.expect(warm_vs.has_value(), "warm disk-cached discover_vs_env succeeds");
            ctx.expect_eq(count_runner.cmd_calls, std::size_t{1},
                          "disk-cached discover_vs_env invokes 0 additional vcvarsall.bat calls");
            argo::toolchain::clear_vs_env_memory_cache();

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
        class OutputFakeRunner final : public argo::process::ProcessRunner {
          public:
            int exit_code = 0;
            std::string output;

            [[nodiscard]] std::expected<argo::process::ProcessResult, std::string>
            run(const argo::process::CommandSpec&) override {
                return argo::process::ProcessResult{exit_code, output};
            }
        };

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
            OutputFakeRunner out_runner;
            out_runner.exit_code = 0;
            out_runner.output = "main.cpp\r\n";
            ScopedCerrCapture cap;
            const auto r = echo_tc.compile_source(
                "src/main.cpp", tmp->path() / "echo_test" / "main.obj", {}, debug_opts, out_runner);
            ctx.expect(r.has_value(), "MsvcToolchain::compile_source exit 0 succeeds");
            ctx.expect_eq(cap.oss.str(), std::string(""),
                          "MsvcToolchain silences filename-only cl.exe stdout on exit 0");
        }

        // Exit 0 + filename + warning -> strips filename, preserves warning verbatim
        {
            OutputFakeRunner out_runner;
            out_runner.exit_code = 0;
            out_runner.output =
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
            OutputFakeRunner out_runner;
            out_runner.exit_code = 2;
            out_runner.output =
                "main.cpp\r\n"
                "src\\main.cpp(7): error C2065: 'bad_sym': undeclared identifier\r\n";
            ScopedCerrCapture cap;
            const auto r = echo_tc.compile_source(
                "src/main.cpp", tmp->path() / "echo_test" / "fail.obj", {}, debug_opts, out_runner);
            ctx.expect(!r.has_value(), "MsvcToolchain::compile_source non-zero exit fails");
            ctx.expect_eq(cap.oss.str(), out_runner.output,
                          "MsvcToolchain preserves full cl.exe output verbatim on non-zero exit");
        }
    }

    return ctx.summary();
}
