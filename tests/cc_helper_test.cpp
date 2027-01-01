import std;
import argo.cc;
import argo.fs;
import argo.process;
import argo.test;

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

            argo::cc::CMakeBuild missing_src;
            missing_src.out_dir(out_dir).emit_stdout(false);
            ctx.expect(!missing_src.build(runner).has_value(),
                       "CMakeBuild rejects empty source_dir");
        }
    }

    // 5. Real live compile of a tiny .c file into libtiny.a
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
            ctx.expect(res.has_value(), "live compile of tiny.c into libtiny.a succeeds");
            if (res) {
                const auto expected_a = out_dir / "libtiny.a";
                ctx.expect_eq(res->artifact_path.string(), expected_a.string(),
                              "live artifact path is libtiny.a");
                const auto ex = argo::fs::exists(expected_a);
                ctx.expect(ex.has_value() && *ex, "libtiny.a exists on disk");
                const auto meta = argo::fs::file_meta(expected_a);
                ctx.expect(meta.has_value() && meta->size > 8, "libtiny.a is non-empty archive");
                const auto bytes = argo::fs::read_text_file(expected_a);
                ctx.expect(bytes.has_value() && bytes->starts_with("!<arch>\n"),
                           "libtiny.a has standalone ar magic header (non-thin)");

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

            // Missing source fails cleanly under real PosixProcessRunner.
            argo::cc::Build missing;
            missing.file(tmp->path() / "does_not_exist.c").out_dir(out_dir).emit_stdout(false);
            ctx.expect(!missing.compile("missing").has_value(),
                       "live compile fails cleanly on missing .c file");
        }
    }

    return ctx.summary();
}
