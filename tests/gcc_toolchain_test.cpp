import std;
import argo.test;
import argo.fs;
import argo.process;
import argo.process.native;
import argo.toolchain;
import argo.toolchain.gcc;

namespace {

// Mock ProcessRunner for deterministic unit tests of GccToolchain without invoking g++.
class FakeProcessRunner final : public argo::process::ProcessRunner {
  public:
    int next_exit_code = 0;
    std::vector<argo::process::CommandSpec> recorded;
    std::vector<std::string> captured_mappers;
    std::string fake_gcm_bytes;
    bool create_fake_gcm_and_obj = false;

    [[nodiscard]] std::expected<argo::process::ProcessResult, std::string>
    run(const argo::process::CommandSpec& spec) override {
        recorded.push_back(spec);

        // Capture any `-fmodule-mapper=<path>` contents while the file is live on disk,
        // and optionally synthesize the temp `.gcm` + `.o` files to test Early-Cutoff.
        std::string mapper_content;
        std::filesystem::path obj_out;
        for (std::size_t i = 0; i < spec.args.size(); ++i) {
            constexpr std::string_view kPrefix = "-fmodule-mapper=";
            if (spec.args[i].starts_with(kPrefix)) {
                const std::filesystem::path map_path(spec.args[i].substr(kPrefix.size()));
                if (const auto txt = argo::fs::read_text_file(map_path)) {
                    mapper_content = *txt;
                }
            }
            if (spec.args[i] == "-o" && i + 1 < spec.args.size()) {
                obj_out = spec.args[i + 1];
            }
        }
        captured_mappers.push_back(mapper_content);

        if (create_fake_gcm_and_obj && next_exit_code == 0) {
            if (!obj_out.empty()) {
                (void)argo::fs::write_text_file(obj_out, "FAKE_OBJ");
            }
            // Write fake bytes to the last mapped `.gcm` path (the output module target).
            std::string_view view(mapper_content);
            std::filesystem::path last_gcm;
            while (!view.empty()) {
                const auto nl = view.find('\n');
                const auto line = (nl == std::string_view::npos) ? view : view.substr(0, nl);
                if (nl == std::string_view::npos) {
                    view = {};
                } else {
                    view.remove_prefix(nl + 1);
                }
                if (const auto sp = line.find(' '); sp != std::string_view::npos) {
                    last_gcm = std::filesystem::path(line.substr(sp + 1));
                }
            }
            if (!last_gcm.empty()) {
                (void)argo::fs::write_text_file(last_gcm, fake_gcm_bytes);
            }
        }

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

} // namespace

int main() {
    argo::test::Context ctx;
    using argo::toolchain::BuildProfile;
    using argo::toolchain::CompileOptions;
    using argo::toolchain::GccConfig;
    using argo::toolchain::GccToolchain;
    using argo::toolchain::ModuleMapping;

    auto tmp = argo::test::TempDir::create("gcc_toolchain");
    ctx.expect(tmp.has_value(), "TempDir created for gcc_toolchain_test");
    if (!tmp) {
        return ctx.summary();
    }

    const GccConfig cfg{"g++-15", "/usr/include/c++/15/bits/std.cc", "", false};
    const GccToolchain tc(cfg);
    const auto debug_opts = CompileOptions::for_profile(BuildProfile::Debug);
    const auto release_opts = CompileOptions::for_profile(BuildProfile::Release);

    // 1. Extended Toolchain virtual methods, module_extension() & deterministic fingerprints
    {
        ctx.expect_eq(tc.toolchain_id(), std::string_view("gcc"),
                      "GccToolchain::toolchain_id() returns gcc");
        ctx.expect_eq(tc.module_extension(), std::string_view(".gcm"),
                      "GccToolchain::module_extension() returns .gcm");
        ctx.expect_eq(tc.object_extension(), std::string_view(".o"),
                      "GccToolchain::object_extension() returns .o");
        ctx.expect_eq(tc.exe_extension(), std::string_view(""),
                      "GccToolchain::exe_extension() returns empty");
        ctx.expect_eq(tc.static_lib_filename("demo"), std::string("libdemo.a"),
                      "GccToolchain::static_lib_filename() returns libdemo.a");
        ctx.expect_eq(tc.import_lib_filename("demo"), std::string(""),
                      "GccToolchain::import_lib_filename() returns empty");
        ctx.expect(tc.depfile_format() == argo::toolchain::DepfileFormat::Makefile,
                   "GccToolchain::depfile_format() returns Makefile");
        ctx.expect(!tc.uses_msvc_flags(), "GccToolchain::uses_msvc_flags() returns false");
        ctx.expect(tc.env_overrides().empty(), "GccToolchain::env_overrides() is empty");

        const auto fp_debug = tc.fingerprint(debug_opts);
        const auto fp_release = tc.fingerprint(release_opts);
        ctx.expect_eq(fp_debug.size(), std::size_t{16}, "GCC fingerprint is 16 hex chars");
        ctx.expect(fp_debug != fp_release, "GCC debug vs release fingerprints differ");

        auto warn_opts = debug_opts;
        warn_opts.flags = {"-Wall", "-Wextra"};
        warn_opts.include_dirs = {"include"};
        warn_opts.defines = {"DEBUG_LOG=1"};
        warn_opts.link_dirs = {"/opt/lib"};
        warn_opts.links = {"m"};
        ctx.expect_eq(tc.std_fingerprint(warn_opts), tc.std_fingerprint(debug_opts),
                      "GCC std_fingerprint ignores non-ABI flags");

        auto asan_opts = debug_opts;
        asan_opts.flags = {"-fsanitize=address"};
        ctx.expect(tc.std_fingerprint(asan_opts) != tc.std_fingerprint(debug_opts),
                   "GCC std_fingerprint invalidates on sanitizer flags");
    }

    // 2. ensure_std_module writes P1184 std.map, compiles std.cc once, and caches hits
    {
        FakeProcessRunner fake;
        fake.create_fake_gcm_and_obj = true;
        fake.fake_gcm_bytes = "FAKE_STD_GCM";

        const auto std_dir = tmp->path() / "std_cache";
        const auto res = tc.ensure_std_module(std_dir, debug_opts, fake);
        ctx.expect(res.has_value(), "GCC ensure_std_module succeeds");
        ctx.expect_eq(fake.recorded.size(), std::size_t{1},
                      "GCC ensure_std_module runs 1 command on cold cache");
        if (res && fake.recorded.size() == 1) {
            ctx.expect_eq(res->pcm.string(), (std_dir / "std.gcm").string(), "std.gcm path");
            ctx.expect_eq(res->obj.string(), (std_dir / "std.o").string(), "std.o path");

            const auto& cmd = fake.recorded[0].args;
            ctx.expect_eq(cmd[0], std::string("g++-15"), "uses configured g++-15");
            ctx.expect(has_arg(cmd, "-std=c++23"), "passes -std=c++23");
            ctx.expect(has_arg(cmd, "-fmodules"), "passes -fmodules");
            ctx.expect(has_arg_prefix(cmd, "-fmodule-mapper="), "passes -fmodule-mapper=");
            ctx.expect(has_arg(cmd, "-O0"), "passes -O0");
            ctx.expect(has_arg(cmd, "-g"), "passes -g");
            ctx.expect(has_arg(cmd, "-c"), "passes -c");
            ctx.expect(has_arg(cmd, "/usr/include/c++/15/bits/std.cc"), "passes std.cc");
            ctx.expect(!has_arg(cmd, "-stdlib=libc++"), "GCC omits -stdlib=libc++");

            // Mapper written before invocation points `std` to a temp `.gcm` path
            ctx.expect(fake.captured_mappers[0].starts_with("std "),
                       "std.map starts with `std <tmp_gcm>`");
            ctx.expect(fake.captured_mappers[0].find(".argo-tmp-") != std::string::npos,
                       "std.map uses atomic temp path during compilation");

            // Committed std.map points to final std.gcm
            const auto final_map = argo::fs::read_text_file(std_dir / "std.map");
            ctx.expect(final_map && *final_map == std::format("std {}\n", res->pcm.string()),
                       "committed std.map points to final std.gcm");
        }

        // Second call hits cache with 0 invocations
        const auto hit = tc.ensure_std_module(std_dir, debug_opts, fake);
        ctx.expect(hit.has_value(), "cached GCC ensure_std_module succeeds");
        ctx.expect_eq(fake.recorded.size(), std::size_t{1},
                      "cached GCC ensure_std_module invokes 0 additional commands");
    }

    // 3. Mapper file format, Early-Cutoff `.gcm` commit, and combined `compile_pcm_to_obj`
    {
        const auto src_dir = tmp->path() / "src";
        const auto pcm_dir = tmp->path() / "pcm";
        const auto obj_dir = tmp->path() / "obj";
        ctx.expect(argo::fs::create_directories(src_dir).has_value(), "create src dir");
        const auto mod_src = src_dir / "math.cppm";
        ctx.expect(argo::fs::write_text_file(mod_src,
                                             "export module demo.math;\n"
                                             "import std;\n"
                                             "export int add(int a, int b) { return a + b; }\n")
                       .has_value(),
                   "write math.cppm");

        const auto gcm_path = pcm_dir / "demo.math.gcm";
        const auto obj_path = obj_dir / "demo.math.o";
        const std::array<ModuleMapping, 1> deps{
            ModuleMapping{"std", tmp->path() / "std_cache" / "std.gcm"},
        };

        FakeProcessRunner fake;
        fake.create_fake_gcm_and_obj = true;
        fake.fake_gcm_bytes = "GCM_BYTES_V1";

        const auto first_changed = tc.precompile_module(mod_src, gcm_path, deps, debug_opts, fake);
        ctx.expect(first_changed.has_value() && *first_changed,
                   "first precompile_module reports changed == true");
        ctx.expect_eq(fake.recorded.size(), std::size_t{1}, "precompile_module runs 1 command");
        if (fake.recorded.size() == 1) {
            const auto& cmd = fake.recorded[0].args;
            ctx.expect(has_arg(cmd, "-fmodules"), "precompile_module passes -fmodules");
            ctx.expect(has_arg(cmd, "-x") && has_arg(cmd, "c++"),
                       "precompile_module passes -x c++ for .cppm");
            ctx.expect(fake.captured_mappers[0].find("std ") != std::string::npos,
                       "mapper contains std dependency");
            ctx.expect(fake.captured_mappers[0].find("demo.math ") != std::string::npos,
                       "mapper contains declared module name demo.math");
            ctx.expect(fake.captured_mappers[0].find(".argo-tmp-") != std::string::npos,
                       "mapper writes self BMI to temp path for Early-Cutoff");
        }

        // compile_pcm_to_obj copies the already-emitted sidecar `.o` with ZERO extra commands!
        const auto obj_res = tc.compile_pcm_to_obj(gcm_path, obj_path, deps, debug_opts, fake);
        ctx.expect(obj_res.has_value(), "compile_pcm_to_obj commits sidecar .o cleanly");
        ctx.expect_eq(fake.recorded.size(), std::size_t{1},
                      "compile_pcm_to_obj runs 0 extra compiler commands when sidecar exists");
        const auto committed_obj = argo::fs::read_text_file(obj_path);
        ctx.expect(committed_obj && *committed_obj == "FAKE_OBJ", "sidecar .o copied to output");

        // Second precompile with IDENTICAL `.gcm` bytes triggers Early-Cutoff (`changed == false`)
        const auto second_changed = tc.precompile_module(mod_src, gcm_path, deps, debug_opts, fake);
        ctx.expect(second_changed.has_value() && !*second_changed,
                   "identical .gcm bytes trigger Early-Cutoff (changed == false)");

        // Third precompile with DIFFERENT `.gcm` bytes commits and returns `changed == true`
        fake.fake_gcm_bytes = "GCM_BYTES_V2";
        const auto third_changed =
            tc.build_module_combined(mod_src, gcm_path, obj_path, deps, debug_opts, fake);
        ctx.expect(third_changed.has_value() && *third_changed,
                   "modified .gcm bytes in build_module_combined return changed == true");
    }

    // 4. wrapper prepending, link_dirs, target_triple, compile_source, check_source, link, ar
    {
        auto opts = debug_opts;
        opts.wrapper = "sccache";
        opts.target_triple = "aarch64-linux-gnu";
        opts.link_dirs = {"/opt/arm64/lib", "-L/usr/aarch64-linux-gnu/lib"};
        opts.links = {"pthread", "-Wl,--as-needed"};

        ctx.expect(tc.fingerprint(opts) != tc.fingerprint(debug_opts),
                   "GCC fingerprint reflects target_triple and link_dirs");
        ctx.expect(tc.std_fingerprint(opts) != tc.std_fingerprint(debug_opts),
                   "GCC std_fingerprint reflects target_triple");

        const auto src_obj = tmp->path() / "cross_obj" / "main.o";
        const std::array<ModuleMapping, 1> deps{
            ModuleMapping{"std", tmp->path() / "std_cache" / "std.gcm"},
        };

        FakeProcessRunner fake;
        ctx.expect(tc.compile_source("src/main.cpp", src_obj, deps, opts, fake).has_value(),
                   "GCC compile_source succeeds");
        ctx.expect(tc.check_source("src/main.cpp", deps, opts, fake).has_value(),
                   "GCC check_source succeeds");

        const std::vector<std::filesystem::path> objs = {src_obj};
        ctx.expect(tc.link_executable(objs, tmp->path() / "app", opts, fake).has_value(),
                   "GCC link_executable succeeds");
        ctx.expect(tc.archive_static_lib(objs, tmp->path() / "libdemo.a", fake).has_value(),
                   "GCC archive_static_lib succeeds");

        ctx.expect_eq(fake.recorded.size(), std::size_t{4}, "4 GCC commands recorded");
        if (fake.recorded.size() == 4) {
            // compile_source: wrapped + target-prefixed cross compiler, NO --target=
            const auto& c_cmd = fake.recorded[0].args;
            ctx.expect_eq(c_cmd[0], std::string("sccache"), "compile_source prepends wrapper");
            ctx.expect_eq(c_cmd[1], std::string("aarch64-linux-gnu-g++-15"),
                          "GCC target_triple selects <triple>-<compiler>");
            ctx.expect(!has_arg_prefix(c_cmd, "--target="),
                       "GCC never emits Clang-only --target= flag");
            ctx.expect(has_arg(c_cmd, "-fmodules"), "compile_source passes -fmodules");
            ctx.expect(has_arg_prefix(c_cmd, "-fmodule-mapper="),
                       "compile_source passes -fmodule-mapper=");

            // check_source: wrapped + -fsyntax-only + no -c/-o
            const auto& chk_cmd = fake.recorded[1].args;
            ctx.expect_eq(chk_cmd[0], std::string("sccache"), "check_source prepends wrapper");
            ctx.expect(has_arg(chk_cmd, "-fsyntax-only"), "check_source passes -fsyntax-only");
            ctx.expect(!has_arg(chk_cmd, "-c"), "check_source omits -c");
            ctx.expect(!has_arg(chk_cmd, "-o"), "check_source omits -o");

            // link_executable: NEVER wrapped, includes -L and -l
            const auto& l_cmd = fake.recorded[2].args;
            ctx.expect_eq(l_cmd[0], std::string("aarch64-linux-gnu-g++-15"),
                          "link_executable NEVER prepends wrapper");
            ctx.expect(has_arg(l_cmd, "-L/opt/arm64/lib"), "link_executable emits -L<dir>");
            ctx.expect(has_arg(l_cmd, "-L/usr/aarch64-linux-gnu/lib"),
                       "link_executable preserves -L prefix");
            ctx.expect(has_arg(l_cmd, "-lpthread"), "link_executable emits -lpthread");
            ctx.expect(has_arg(l_cmd, "-Wl,--as-needed"), "link_executable preserves -Wl,");

            // archive_static_lib: NEVER wrapped
            const auto& a_cmd = fake.recorded[3].args;
            ctx.expect_eq(a_cmd[0], std::string("ar"), "archive_static_lib invokes ar directly");
            ctx.expect_eq(a_cmd[1], std::string("rcsT"), "archive_static_lib passes rcsT");
        }
    }

    // 5. Real g++-15 end-to-end smoke compile + link + run (guarded by discover_gcc_config)
    if (auto discovered = argo::toolchain::discover_gcc_config()) {
        // Disable global cache in test so everything stays isolated in TempDir
        discovered->use_global_std_cache = false;
        const GccToolchain real_tc(*discovered);
        argo::process::NativeProcessRunner real_runner;

        const auto smoke_dir = tmp->path() / "real_gcc_smoke";
        const auto pcm_dir = smoke_dir / "pcm";
        const auto obj_dir = smoke_dir / "obj";
        ctx.expect(argo::fs::create_directories(smoke_dir).has_value(), "create real smoke dir");

        const auto part_src = smoke_dir / "part.cppm";
        const auto mod_src = smoke_dir / "demo.cppm";
        const auto main_src = smoke_dir / "main.cpp";
        ctx.expect(argo::fs::write_text_file(part_src, "export module demo:part;\n"
                                                       "export int base_val() { return 12; }\n")
                       .has_value(),
                   "write partition source");
        ctx.expect(argo::fs::write_text_file(mod_src,
                                             "export module demo;\n"
                                             "export import :part;\n"
                                             "export int compute() { return base_val() + 30; }\n")
                       .has_value(),
                   "write primary module source");
        ctx.expect(argo::fs::write_text_file(main_src,
                                             "import demo;\n"
                                             "int main() { return compute() == 42 ? 0 : 1; }\n")
                       .has_value(),
                   "write main.cpp");

        const auto part_gcm = pcm_dir / "demo--part.gcm";
        const auto part_obj = obj_dir / "demo--part.o";
        const auto demo_gcm = pcm_dir / "demo.gcm";
        const auto demo_obj = obj_dir / "demo.o";
        const auto main_obj = obj_dir / "main.o";
        const auto exe_path = smoke_dir / "demo_app";

        // Compile partition via precompile_module + compile_pcm_to_obj
        const auto p_res =
            real_tc.precompile_module(part_src, part_gcm, {}, debug_opts, real_runner);
        ctx.expect(p_res.has_value() && *p_res, "real g++ precompile_module(demo:part) succeeds");
        ctx.expect(
            real_tc.compile_pcm_to_obj(part_gcm, part_obj, {}, debug_opts, real_runner).has_value(),
            "real g++ compile_pcm_to_obj(demo:part) succeeds");

        // Compile primary module via build_module_combined
        const std::array<ModuleMapping, 1> part_dep{ModuleMapping{"demo:part", part_gcm}};
        const auto m_res = real_tc.build_module_combined(mod_src, demo_gcm, demo_obj, part_dep,
                                                         debug_opts, real_runner);
        ctx.expect(m_res.has_value() && *m_res, "real g++ build_module_combined(demo) succeeds");

        // Recompile primary module unchanged -> Early-Cutoff returns false!
        const auto m_cutoff = real_tc.build_module_combined(mod_src, demo_gcm, demo_obj, part_dep,
                                                            debug_opts, real_runner);
        ctx.expect(m_cutoff.has_value() && !*m_cutoff,
                   "real g++ identical .gcm triggers Early-Cutoff (changed == false)");

        // Check + compile main.cpp
        const std::array<ModuleMapping, 2> all_deps{
            ModuleMapping{"demo:part", part_gcm},
            ModuleMapping{"demo", demo_gcm},
        };
        ctx.expect(real_tc.check_source(main_src, all_deps, debug_opts, real_runner).has_value(),
                   "real g++ check_source(main.cpp) succeeds");
        ctx.expect(real_tc.compile_source(main_src, main_obj, all_deps, debug_opts, real_runner)
                       .has_value(),
                   "real g++ compile_source(main.cpp) succeeds");

        // Archive module objects into static lib & link executable
        const std::array<std::filesystem::path, 2> lib_objs{part_obj, demo_obj};
        const auto lib_a = smoke_dir / "libdemo.a";
        ctx.expect(real_tc.archive_static_lib(lib_objs, lib_a, real_runner).has_value(),
                   "real ar archive_static_lib succeeds");

        const std::array<std::filesystem::path, 2> link_objs{main_obj, lib_a};
        ctx.expect(
            real_tc.link_executable(link_objs, exe_path, debug_opts, real_runner).has_value(),
            "real g++ link_executable succeeds");

        // Execute compiled binary and verify exit code 0 (compute() == 42)
        const auto run_res = real_runner.run(
            argo::process::CommandSpec{{exe_path.string()}, std::nullopt, /*capture_output=*/true});
        ctx.expect(run_res.has_value() && run_res->exit_code == 0,
                   "real g++ compiled C++23 module binary exits 0 (compute() == 42)");

        // 5b. Real GCC C17 compile (-fPIC + depfile) + -shared .so + ar rcs staticlib + -flto
        const auto c_hdr = smoke_dir / "gmath.h";
        const auto c_src = smoke_dir / "gmath.c";
        const auto c_drv = smoke_dir / "gdrive.c";
        ctx.expect(argo::fs::write_text_file(c_hdr, "int g_mul(int a, int b);\n").has_value(),
                   "write gmath.h");
        ctx.expect(argo::fs::write_text_file(c_src, "#include \"gmath.h\"\n"
                                                    "int g_mul(int a, int b) { return a * b; }\n")
                       .has_value(),
                   "write gmath.c");
        ctx.expect(argo::fs::write_text_file(
                       c_drv, "#include \"gmath.h\"\n"
                              "int main(void) { return g_mul(6, 7) == 42 ? 0 : 1; }\n")
                       .has_value(),
                   "write gdrive.c");

        auto pic_opts = release_opts;
        pic_opts.pic = true;
        pic_opts.include_dirs = {smoke_dir.string()};
        const auto gmath_o = obj_dir / "gmath.o";
        const auto gmath_d = obj_dir / "gmath.d";
        ctx.expect(
            real_tc.compile_c_source(c_src, gmath_o, pic_opts, real_runner, gmath_d).has_value(),
            "real gcc-15 compile_c_source succeeds");
        const auto d_txt = argo::fs::read_text_file(gmath_d);
        ctx.expect(d_txt.has_value() && d_txt->find("gmath.h") != std::string::npos,
                   "real gcc-15 emitted depfile containing gmath.h");

        const std::array<std::filesystem::path, 1> c_objs{gmath_o};
        const auto so_path = smoke_dir / "libgmath.so";
        ctx.expect(real_tc.link_shared_lib(c_objs, so_path, pic_opts, real_runner).has_value(),
                   "real g++-15 link_shared_lib produces .so");
        const auto a_path = smoke_dir / "libgmath_standalone.a";
        ctx.expect(real_tc.archive_standalone_lib(c_objs, a_path, real_runner).has_value(),
                   "real ar archive_standalone_lib produces standalone .a");
        const auto a_bytes = argo::fs::read_text_file(a_path);
        ctx.expect(a_bytes.has_value() && a_bytes->starts_with("!<arch>\n"),
                   "GCC standalone archive has !<arch> header");

        auto lto_opts = release_opts;
        lto_opts.lto = "thin";
        lto_opts.include_dirs = {smoke_dir.string()};
        const auto lto_c_o = obj_dir / "gmath_lto.o";
        const auto lto_drv_o = obj_dir / "gdrive_lto.o";
        const auto lto_exe = smoke_dir / "gcc_lto_app";
        ctx.expect(real_tc.compile_c_source(c_src, lto_c_o, lto_opts, real_runner).has_value(),
                   "real gcc-15 -flto compile gmath.c succeeds");
        ctx.expect(real_tc.compile_c_source(c_drv, lto_drv_o, lto_opts, real_runner).has_value(),
                   "real gcc-15 -flto compile gdrive.c succeeds");
        const std::array<std::filesystem::path, 2> lto_objs{lto_drv_o, lto_c_o};
        ctx.expect(real_tc.link_executable(lto_objs, lto_exe, lto_opts, real_runner).has_value(),
                   "real g++-15 -flto link_executable succeeds");
        const auto lto_run =
            real_runner.run(argo::process::CommandSpec{{lto_exe.string()}, std::nullopt, true});
        ctx.expect(lto_run.has_value() && lto_run->exit_code == 0,
                   "real GCC -flto binary runs and exits 0");
    }

    // 6. Mocked v0.4/v0.5 GCC flag checks: pic, lto, pgo, compile_c_source, link_shared_lib,
    //    archive_standalone_lib
    {
        auto opts = release_opts;
        opts.pic = true;
        opts.lto = "thin";
        opts.pgo_generate = true;
        opts.include_dirs = {"inc"};
        opts.defines = {"ARGO_FEATURE_TLS=1"};
        opts.flags = {"-Wall", "-std=c++23", "-fmodules"};
        opts.link_dirs = {"/opt/lib"};
        opts.links = {"z"};
        opts.target_triple = "aarch64-linux-gnu";
        opts.wrapper = "sccache";

        ctx.expect(tc.fingerprint(opts) != tc.fingerprint(release_opts),
                   "GCC pic+lto+pgo invalidates fingerprint");
        ctx.expect(tc.std_fingerprint(opts) != tc.std_fingerprint(release_opts),
                   "GCC pic+lto invalidates std_fingerprint");

        FakeProcessRunner fake;
        const auto c_obj = tmp->path() / "c_mock" / "foo.o";
        const auto c_dep = tmp->path() / "c_mock" / "foo.d";
        ctx.expect(tc.compile_c_source("src/foo.c", c_obj, opts, fake, c_dep).has_value(),
                   "GCC compile_c_source succeeds");
        const std::vector<std::filesystem::path> objs = {c_obj};
        ctx.expect(tc.link_shared_lib(objs, tmp->path() / "libfoo.so", opts, fake).has_value(),
                   "GCC link_shared_lib succeeds");
        ctx.expect(tc.archive_standalone_lib(objs, tmp->path() / "libfoo.a", fake).has_value(),
                   "GCC archive_standalone_lib succeeds");

        ctx.expect_eq(fake.recorded.size(), std::size_t{3}, "3 GCC v0.4/v0.5 commands recorded");
        if (fake.recorded.size() == 3) {
            const auto& c_cmd = fake.recorded[0].args;
            ctx.expect_eq(c_cmd[0], std::string("sccache"),
                          "GCC compile_c_source prepends wrapper");
            ctx.expect_eq(c_cmd[1], std::string("aarch64-linux-gnu-gcc-15"),
                          "GCC compile_c_source selects <triple>-gcc-15");
            ctx.expect(has_arg(c_cmd, "-std=c17"), "GCC compile_c_source passes -std=c17");
            ctx.expect(!has_arg(c_cmd, "-std=c++23") && !has_arg(c_cmd, "-fmodules"),
                       "GCC compile_c_source strips C++-only flags");
            ctx.expect(has_arg(c_cmd, "-fPIC"), "GCC compile_c_source passes -fPIC");
            ctx.expect(has_arg(c_cmd, "-flto"), "GCC compile_c_source passes -flto");
            ctx.expect(has_arg(c_cmd, "-fprofile-generate"),
                       "GCC compile_c_source passes -fprofile-generate");
            ctx.expect(has_arg(c_cmd, "-MMD") && has_arg(c_cmd, "-MF") &&
                           has_arg(c_cmd, c_dep.string()),
                       "GCC compile_c_source passes -MMD -MF <depfile>");

            const auto& so_cmd = fake.recorded[1].args;
            ctx.expect_eq(so_cmd[0], std::string("aarch64-linux-gnu-g++-15"),
                          "GCC link_shared_lib NEVER prepends wrapper");
            ctx.expect(has_arg(so_cmd, "-shared"), "GCC link_shared_lib passes -shared");
            ctx.expect(has_arg(so_cmd, "-Wl,-soname,libfoo.so"),
                       "GCC link_shared_lib passes -Wl,-soname");
            ctx.expect(has_arg(so_cmd, "-flto"), "GCC link_shared_lib passes -flto");
            ctx.expect(has_arg(so_cmd, "-fprofile-generate"),
                       "GCC link_shared_lib passes -fprofile-generate");

            const auto& ar_cmd = fake.recorded[2].args;
            ctx.expect_eq(ar_cmd[0], std::string("ar"), "GCC archive_standalone_lib invokes ar");
            ctx.expect_eq(ar_cmd[1], std::string("rcs"),
                          "GCC archive_standalone_lib passes non-thin rcs");
        }

        // Verify pgo_use on GCC emits -fprofile-use=<p>
        auto pgo_use = release_opts;
        pgo_use.pgo_use = "/tmp/gcda_dir";
        FakeProcessRunner pgo_fake;
        ctx.expect(tc.link_executable(objs, tmp->path() / "pgo_app", pgo_use, pgo_fake).has_value(),
                   "GCC link_executable with pgo_use succeeds");
        if (pgo_fake.recorded.size() == 1) {
            ctx.expect(has_arg(pgo_fake.recorded[0].args, "-fprofile-use=/tmp/gcda_dir"),
                       "GCC pgo_use emits -fprofile-use=<dir>");
        }

        // Verify GCC with lld linker omits -fuse-ld=lld when LTO is enabled (lld cannot read
        // GCC GIMPLE LTO bitcode), while keeping -fuse-ld=lld when LTO is off
        const GccToolchain lld_gcc(
            GccConfig{"g++-15", "/usr/include/c++/15/bits/std.cc", "lld", false});
        FakeProcessRunner lld_fake;
        ctx.expect(lld_gcc.link_executable(objs, tmp->path() / "no_lto", release_opts, lld_fake)
                       .has_value(),
                   "GCC+lld link without LTO succeeds");
        auto lto_only = release_opts;
        lto_only.lto = "fat";
        ctx.expect(
            lld_gcc.link_executable(objs, tmp->path() / "with_lto", lto_only, lld_fake).has_value(),
            "GCC+lld link with LTO succeeds");
        if (lld_fake.recorded.size() == 2) {
            ctx.expect(has_arg(lld_fake.recorded[0].args, "-fuse-ld=lld"),
                       "GCC+lld keeps -fuse-ld=lld when LTO is off");
            ctx.expect(!has_arg(lld_fake.recorded[1].args, "-fuse-ld=lld"),
                       "GCC+lld omits -fuse-ld=lld when LTO is active");
        }
    }

    // 7. link_flags, third-party links formats, and run_checked command diagnostics
    {
        auto lf_opts = debug_opts;
        lf_opts.link_flags = {"-Wl,-rpath,$ORIGIN/lib", "-rdynamic"};

        ctx.expect(tc.fingerprint(lf_opts) != tc.fingerprint(debug_opts),
                   "link_flags invalidates GCC fingerprint");
        ctx.expect_eq(tc.std_fingerprint(lf_opts), tc.std_fingerprint(debug_opts),
                      "link_flags does not invalidate GCC std_fingerprint");

        const std::array<ModuleMapping, 1> deps{
            ModuleMapping{"std", tmp->path() / "std_cache" / "std.gcm"},
        };
        const auto mod_args = tc.module_compile_args("src/a.cppm", "pcm/a.gcm", deps, lf_opts);
        ctx.expect(!has_arg(mod_args, "-Wl,-rpath,$ORIGIN/lib") && !has_arg(mod_args, "-rdynamic"),
                   "GCC module_compile_args omits link_flags");

        FakeProcessRunner lf_fake;
        const auto lf_obj = tmp->path() / "lf_obj" / "main.o";
        ctx.expect(tc.compile_source("src/main.cpp", lf_obj, deps, lf_opts, lf_fake).has_value(),
                   "GCC compile_source with link_flags succeeds");
        const std::vector<std::filesystem::path> objs = {lf_obj};
        ctx.expect(tc.link_executable(objs, tmp->path() / "lf_app", lf_opts, lf_fake).has_value(),
                   "GCC link_executable with link_flags succeeds");
        ctx.expect(
            tc.link_shared_lib(objs, tmp->path() / "liblf_app.so", lf_opts, lf_fake).has_value(),
            "GCC link_shared_lib with link_flags succeeds");

        ctx.expect_eq(lf_fake.recorded.size(), std::size_t{3}, "3 GCC link_flags commands");
        if (lf_fake.recorded.size() == 3) {
            const auto& compile_cmd = lf_fake.recorded[0].args;
            ctx.expect(!has_arg(compile_cmd, "-Wl,-rpath,$ORIGIN/lib") &&
                           !has_arg(compile_cmd, "-rdynamic"),
                       "GCC compile_source omits link_flags");

            const auto& exe_cmd = lf_fake.recorded[1].args;
            ctx.expect(has_arg(exe_cmd, "-Wl,-rpath,$ORIGIN/lib") &&
                           has_arg(exe_cmd, "-rdynamic"),
                       "GCC link_executable passes link_flags");

            const auto& so_cmd = lf_fake.recorded[2].args;
            ctx.expect(has_arg(so_cmd, "-Wl,-rpath,$ORIGIN/lib") &&
                           has_arg(so_cmd, "-rdynamic"),
                       "GCC link_shared_lib passes link_flags");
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
        ctx.expect(
            tc.link_executable(objs, tmp->path() / "ctp_app", links_opts, links_fake).has_value(),
            "GCC link_executable with third-party links succeeds");
        if (links_fake.recorded.size() == 1) {
            const auto& cmd = links_fake.recorded[0].args;
            ctx.expect_eq(std::ranges::count(cmd, std::string("-l:thostmduserapi_se.so")),
                          std::ptrdiff_t{3},
                          "GCC colon, dylib=colon, and bare .so all emit -l:thostmduserapi_se.so");
            ctx.expect(has_arg(cmd, "-l:libfoo.so.1"), "GCC versioned .so.1 emits -l:libfoo.so.1");
            ctx.expect(has_arg(cmd, "/opt/ctp/thostmduserapi_se.so"),
                       "GCC path library emitted verbatim");
            ctx.expect(has_arg(cmd, "-l:libmyarchive.a"),
                       "GCC static=myarchive emits -l:libmyarchive.a");
            ctx.expect(has_arg(cmd, "-l:custom.a"), "GCC static=:custom.a emits -l:custom.a");
            ctx.expect(has_arg(cmd, "-lpthread"), "GCC bare pthread emits -lpthread");
        }

        // Failing link_executable includes formatted command in error string
        FakeProcessRunner fail_fake;
        fail_fake.next_exit_code = 1;
        auto fail_opts = debug_opts;
        fail_opts.link_dirs = {"/opt/ctp/lib"};
        fail_opts.links = {"pthread", ":thostmduserapi_se.so"};
        const auto fail_res =
            tc.link_executable(objs, tmp->path() / "fail_app", fail_opts, fail_fake);
        ctx.expect(!fail_res.has_value(), "failing GCC link_executable returns unexpected");
        if (!fail_res) {
            ctx.expect(fail_res.error().find("command:") != std::string::npos,
                       "GCC link error includes 'command:'");
            ctx.expect(fail_res.error().find("-L/opt/ctp/lib") != std::string::npos,
                       "GCC link error includes -L dir");
            ctx.expect(fail_res.error().find("-lpthread") != std::string::npos,
                       "GCC link error includes -lpthread");
            ctx.expect(fail_res.error().find("-l:thostmduserapi_se.so") != std::string::npos,
                       "GCC link error includes -l:thostmduserapi_se.so");
        }
    }

    // 8. Issue #9: GCC std_fingerprint & ensure_std_module include PCM/GCM-compat flags
    {
        const auto base_std_fp = tc.std_fingerprint(release_opts);
        const std::array<std::string_view, 8> gcm_flags = {
            "-fno-math-errno",
            "-ffast-math",
            "-fno-exceptions",
            "-fno-rtti",
            "-march=native",
            "-mavx2",
            "-D_GLIBCXX_DEBUG",
            "-D_GLIBCXX_ASSERTIONS",
        };
        for (const auto flag : gcm_flags) {
            auto opts = release_opts;
            opts.flags = {std::string(flag)};
            ctx.expect(tc.std_fingerprint(opts) != base_std_fp,
                       std::format("GCC std_fingerprint invalidates on {}", flag));
        }

        auto gcm_opts = release_opts;
        gcm_opts.flags = {"-Wall", "-march=native", "-fno-math-errno", "-fno-exceptions",
                          "-D_GLIBCXX_ASSERTIONS"};
        FakeProcessRunner gcm_fake;
        gcm_fake.create_fake_gcm_and_obj = true;
        gcm_fake.fake_gcm_bytes = "FAKE_GCM_COMPAT";
        const auto gcm_std_dir = tmp->path() / "gcc_std_compat";
        ctx.expect(tc.ensure_std_module(gcm_std_dir, gcm_opts, gcm_fake).has_value(),
                   "GCC ensure_std_module succeeds with GCM-compat flags");
        ctx.expect_eq(gcm_fake.recorded.size(), std::size_t{1},
                      "GCC ensure_std_module runs 1 command");
        if (gcm_fake.recorded.size() == 1) {
            const auto& cmd = gcm_fake.recorded[0].args;
            ctx.expect(has_arg(cmd, "-march=native"),
                       "GCC ensure_std_module passes -march=native");
            ctx.expect(has_arg(cmd, "-fno-math-errno"),
                       "GCC ensure_std_module passes -fno-math-errno");
            ctx.expect(has_arg(cmd, "-fno-exceptions"),
                       "GCC ensure_std_module passes -fno-exceptions");
            ctx.expect(has_arg(cmd, "-D_GLIBCXX_ASSERTIONS"),
                       "GCC ensure_std_module passes -D_GLIBCXX_ASSERTIONS");
            ctx.expect(!has_arg(cmd, "-Wall"),
                       "GCC ensure_std_module omits non-GCM warning flags like -Wall");
        }
    }

    // 9. Issue #10.3: GCC CompileOptions::system_include_dirs -> `-isystem <dir>` + fingerprint
    {
        auto sys_opts = debug_opts;
        sys_opts.system_include_dirs = {"/third_party/include", "", "/opt/sdk/inc"};

        auto reg_opts = debug_opts;
        reg_opts.include_dirs = {"/third_party/include", "/opt/sdk/inc"};

        ctx.expect(tc.fingerprint(sys_opts) != tc.fingerprint(debug_opts),
                   "GCC fingerprint invalidates on system_include_dirs");
        ctx.expect(tc.fingerprint(sys_opts) != tc.fingerprint(reg_opts),
                   "GCC fingerprint distinguishes system_include_dirs from include_dirs");
        ctx.expect_eq(tc.std_fingerprint(sys_opts), tc.std_fingerprint(debug_opts),
                      "GCC std_fingerprint ignores system_include_dirs");

        const std::array<ModuleMapping, 1> deps{
            ModuleMapping{"std", tmp->path() / "std_cache" / "std.gcm"},
        };
        const auto src_args =
            tc.source_compile_args("src/main.cpp", "obj/main.o", deps, sys_opts);
        const auto mod_args = tc.module_compile_args("src/a.cppm", "pcm/a.gcm", deps, sys_opts);
        const auto c_args = tc.c_source_compile_args("src/c.c", "obj/c.o", sys_opts);

        ctx.expect(has_arg_pair(src_args, "-isystem", "/third_party/include") &&
                       has_arg_pair(src_args, "-isystem", "/opt/sdk/inc"),
                   "GCC source_compile_args emits -isystem <dir>");
        ctx.expect(!has_arg_pair(src_args, "-isystem", ""),
                   "GCC source_compile_args skips empty system_include_dirs entries");
        ctx.expect(has_arg_pair(mod_args, "-isystem", "/third_party/include") &&
                       has_arg_pair(mod_args, "-isystem", "/opt/sdk/inc"),
                   "GCC module_compile_args emits -isystem <dir>");
        ctx.expect(has_arg_pair(c_args, "-isystem", "/third_party/include") &&
                       has_arg_pair(c_args, "-isystem", "/opt/sdk/inc"),
                   "GCC c_source_compile_args emits -isystem <dir>");

        FakeProcessRunner sys_fake;
        const auto b_gcm = tmp->path() / "sys_pcm" / "b.gcm";
        const auto b_obj = tmp->path() / "sys_obj" / "b.o";
        ctx.expect(
            tc.build_module_combined("src/b.cppm", b_gcm, b_obj, deps, sys_opts, sys_fake)
                .has_value(),
            "GCC build_module_combined with system_include_dirs succeeds");
        ctx.expect(tc.check_source("src/main.cpp", deps, sys_opts, sys_fake).has_value(),
                   "GCC check_source with system_include_dirs succeeds");
        if (sys_fake.recorded.size() == 2) {
            ctx.expect(has_arg_pair(sys_fake.recorded[0].args, "-isystem", "/third_party/include"),
                       "GCC build_module_combined emits -isystem <dir>");
            ctx.expect(has_arg_pair(sys_fake.recorded[1].args, "-isystem", "/third_party/include"),
                       "GCC check_source emits -isystem <dir>");
        }
    }

    // 10. Multi-edition C++ standards on GCC: C++17 omits -fmodules/-fmodule-mapper,
    //     C++20 keeps -fmodules, C++26 std_fingerprint differs from C++23, and
    //     ensure_std_module rejects < C++23
    {
        auto opts_17 = debug_opts;
        opts_17.cxx_standard = "c++17";
        auto opts_20 = debug_opts;
        opts_20.cxx_standard = "c++20";
        auto opts_26 = debug_opts;
        opts_26.cxx_standard = "c++26";

        ctx.expect(tc.std_fingerprint(opts_26) != tc.std_fingerprint(debug_opts),
                   "GCC std_fingerprint distinguishes c++26 from c++23");
        ctx.expect(tc.fingerprint(opts_17) != tc.fingerprint(debug_opts),
                   "GCC fingerprint distinguishes c++17 from c++23");
        ctx.expect(tc.fingerprint(opts_20) != tc.fingerprint(opts_26),
                   "GCC fingerprint distinguishes c++20 from c++26");

        // C++17 source_compile_args: -std=c++17 and NO -fmodules / NO -fmodule-mapper=
        const auto args_17 = tc.source_compile_args("src/legacy.cpp", "obj/legacy.o", {}, opts_17);
        ctx.expect(has_arg(args_17, "-std=c++17"), "GCC c++17 source_compile_args emits -std=c++17");
        ctx.expect(!has_arg(args_17, "-fmodules"),
                   "GCC c++17 source_compile_args omits -fmodules");
        ctx.expect(!has_arg_prefix(args_17, "-fmodule-mapper="),
                   "GCC c++17 source_compile_args omits -fmodule-mapper=");

        // C++20 source_compile_args & module_compile_args: -std=c++20 + -fmodules
        const auto args_20 = tc.source_compile_args("src/mod.cpp", "obj/mod.o", {}, opts_20);
        ctx.expect(has_arg(args_20, "-std=c++20"), "GCC c++20 source_compile_args emits -std=c++20");
        ctx.expect(has_arg(args_20, "-fmodules"), "GCC c++20 source_compile_args passes -fmodules");
        ctx.expect(has_arg_prefix(args_20, "-fmodule-mapper="),
                   "GCC c++20 source_compile_args passes -fmodule-mapper=");

        const auto mod_args_20 =
            tc.module_compile_args("src/m.cppm", "pcm/m.gcm", {}, opts_20);
        ctx.expect(has_arg(mod_args_20, "-std=c++20") && has_arg(mod_args_20, "-fmodules"),
                   "GCC c++20 module_compile_args passes -std=c++20 and -fmodules");

        // compile_source & check_source for c++17 vs c++20 (and skipping empty ModuleMapping)
        const std::array<ModuleMapping, 2> mixed_empty{
            ModuleMapping{"std", {}},
            ModuleMapping{"demo", tmp->path() / "std_cache" / "demo.gcm"},
        };
        FakeProcessRunner ed_fake;
        const auto obj17 = tmp->path() / "ed17" / "legacy.o";
        const auto obj20 = tmp->path() / "ed20" / "mod.o";
        ctx.expect(tc.compile_source("src/legacy.cpp", obj17, {}, opts_17, ed_fake).has_value(),
                   "GCC compile_source c++17 succeeds");
        ctx.expect(tc.check_source("src/legacy.cpp", {}, opts_17, ed_fake).has_value(),
                   "GCC check_source c++17 succeeds");
        ctx.expect(
            tc.compile_source("src/mod.cpp", obj20, mixed_empty, opts_20, ed_fake).has_value(),
            "GCC compile_source c++20 succeeds");
        ctx.expect(tc.check_source("src/mod.cpp", mixed_empty, opts_20, ed_fake).has_value(),
                   "GCC check_source c++20 succeeds");
        ctx.expect_eq(ed_fake.recorded.size(), std::size_t{4}, "4 GCC multi-edition commands");
        if (ed_fake.recorded.size() == 4) {
            // c++17 compile_source
            ctx.expect(has_arg(ed_fake.recorded[0].args, "-std=c++17"),
                       "GCC compile_source c++17 passes -std=c++17");
            ctx.expect(!has_arg(ed_fake.recorded[0].args, "-fmodules") &&
                           !has_arg_prefix(ed_fake.recorded[0].args, "-fmodule-mapper="),
                       "GCC compile_source c++17 omits -fmodules and -fmodule-mapper=");
            const auto map17_exists = argo::fs::exists(tmp->path() / "ed17" / "legacy.o.map");
            ctx.expect(map17_exists && !*map17_exists,
                       "GCC compile_source c++17 does not write a .map file");

            // c++17 check_source
            ctx.expect(has_arg(ed_fake.recorded[1].args, "-std=c++17"),
                       "GCC check_source c++17 passes -std=c++17");
            ctx.expect(!has_arg(ed_fake.recorded[1].args, "-fmodules") &&
                           !has_arg_prefix(ed_fake.recorded[1].args, "-fmodule-mapper="),
                       "GCC check_source c++17 omits -fmodules and -fmodule-mapper=");

            // c++20 compile_source: has -std=c++20 + -fmodules, skips empty std mapping in .map
            ctx.expect(has_arg(ed_fake.recorded[2].args, "-std=c++20") &&
                           has_arg(ed_fake.recorded[2].args, "-fmodules"),
                       "GCC compile_source c++20 passes -std=c++20 and -fmodules");
            ctx.expect(ed_fake.captured_mappers[2].find("std ") == std::string::npos,
                       "GCC mapper skips ModuleMapping with empty pcm path");
            ctx.expect(ed_fake.captured_mappers[2].find("demo ") != std::string::npos,
                       "GCC mapper preserves non-empty ModuleMapping");

            // c++20 check_source
            ctx.expect(has_arg(ed_fake.recorded[3].args, "-std=c++20") &&
                           has_arg(ed_fake.recorded[3].args, "-fmodules"),
                       "GCC check_source c++20 passes -std=c++20 and -fmodules");
        }

        // ensure_std_module rejects < c++23 and passes -std=c++26 for c++26
        FakeProcessRunner std_fake;
        std_fake.create_fake_gcm_and_obj = true;
        std_fake.fake_gcm_bytes = "STD26_GCM";
        ctx.expect(!tc.ensure_std_module(tmp->path() / "gstd17", opts_17, std_fake).has_value(),
                   "GCC ensure_std_module rejects c++17");
        ctx.expect(!tc.ensure_std_module(tmp->path() / "gstd20", opts_20, std_fake).has_value(),
                   "GCC ensure_std_module rejects c++20");
        ctx.expect_eq(std_fake.recorded.size(), std::size_t{0},
                      "rejected GCC ensure_std_module runs 0 commands");
        ctx.expect(tc.ensure_std_module(tmp->path() / "gstd26", opts_26, std_fake).has_value(),
                   "GCC ensure_std_module succeeds for c++26");
        if (std_fake.recorded.size() == 1) {
            ctx.expect(has_arg(std_fake.recorded[0].args, "-std=c++26"),
                       "GCC ensure_std_module passes -std=c++26");
        }

        // Clang-only -Wdangling flag family is translated to GCC's -Wdangling-pointer
        {
            auto dang_opts = opts_17;
            dang_opts.flags = {
                "-ftrivial-auto-var-init=zero",
                "-D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_EXTENSIVE",
                "-Wdangling",
                "-Wno-dangling",
                "-Werror=dangling",
            };
            const auto dang_cpp = tc.source_compile_args("src/a.cpp", "obj/a.o", {}, dang_opts);
            const auto dang_c = tc.c_source_compile_args("src/a.c", "obj/a.o", dang_opts);
            ctx.expect(!has_arg(dang_cpp, "-Wdangling") &&
                           has_arg(dang_cpp, "-Wdangling-pointer"),
                       "GCC source_compile_args translates -Wdangling to -Wdangling-pointer");
            ctx.expect(!has_arg(dang_cpp, "-Wno-dangling") &&
                           has_arg(dang_cpp, "-Wno-dangling-pointer"),
                       "GCC source_compile_args translates -Wno-dangling to -Wno-dangling-pointer");
            ctx.expect(!has_arg(dang_cpp, "-Werror=dangling") &&
                           has_arg(dang_cpp, "-Werror=dangling-pointer"),
                       "GCC source_compile_args translates -Werror=dangling");
            ctx.expect(!has_arg(dang_c, "-Wdangling") && has_arg(dang_c, "-Wdangling-pointer"),
                       "GCC c_source_compile_args translates -Wdangling to -Wdangling-pointer");
        }

        // Optional real-GCC check compiling a plain C++17 source with NO -fmodules
        // and default scaffold [profile.dev] flags (including -Wdangling)
        if (auto discovered = argo::toolchain::discover_gcc_config()) {
            discovered->use_global_std_cache = false;
            const GccToolchain real_tc(*discovered);
            argo::process::NativeProcessRunner real_runner;

            const auto ed_dir = tmp->path() / "real_gcc_ed17";
            ctx.expect(argo::fs::create_directories(ed_dir).has_value(),
                       "create real GCC c++17 dir");
            const auto src17 = ed_dir / "plain17.cpp";
            const auto obj17_real = ed_dir / "plain17.o";
            const auto exe17_real = ed_dir / "plain17";
            ctx.expect(argo::fs::write_text_file(
                           src17, "#include <optional>\n"
                                  "#if __cplusplus != 201703L\n"
                                  "#error expected C++17\n"
                                  "#endif\n"
                                  "int main() { std::optional<int> v = 7; return *v == 7 ? 0 : 1; }\n")
                           .has_value(),
                       "write real GCC plain17.cpp");
            auto real_opts_17 = opts_17;
            real_opts_17.flags = {
                "-ftrivial-auto-var-init=zero",
                "-D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_EXTENSIVE",
                "-Wdangling",
            };
            ctx.expect(real_tc.check_source(src17, {}, real_opts_17, real_runner).has_value(),
                       "real GCC check_source succeeds on plain C++17 with scaffold flags");
            ctx.expect(
                real_tc.compile_source(src17, obj17_real, {}, real_opts_17, real_runner)
                    .has_value(),
                "real GCC compile_source succeeds on plain C++17 without -fmodules");
            const std::array<std::filesystem::path, 1> link17{obj17_real};
            ctx.expect(
                real_tc.link_executable(link17, exe17_real, real_opts_17, real_runner).has_value(),
                "real GCC link_executable succeeds on plain C++17");
            const auto run17 = real_runner.run(
                argo::process::CommandSpec{{exe17_real.string()}, std::nullopt, true});
            ctx.expect(run17.has_value() && run17->exit_code == 0,
                       "real GCC plain C++17 binary exits 0");
        }
    }

    return ctx.summary();
}
