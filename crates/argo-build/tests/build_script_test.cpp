import std;
import argo.test;
import argo.fs;
import argo.process;
import argo.build.script;

namespace {

class MockBuildScriptRunner final : public argo::process::ProcessRunner {
  public:
    int exit_code = 0;
    std::string stdout_text;
    std::string stderr_text;
    std::vector<argo::process::CommandSpec> recorded;

    [[nodiscard]] std::expected<argo::process::ProcessResult, std::string>
    run(const argo::process::CommandSpec& spec) override {
        recorded.push_back(spec);
        return argo::process::ProcessResult{exit_code, stdout_text + stderr_text, stdout_text,
                                            stderr_text};
    }
};

} // namespace

int main() {
    argo::test::Context ctx;

    // 1. parse_build_script_directives: all Spec §2.5 directives, non-argo lines, unknown warning
    {
        const std::string raw = "plain debug line ignored\n"
                                "argo:rerun-if-changed=assets/data.txt\r\n"
                                "argo:rerun-if-changed=/abs/watched.cfg\n"
                                "argo:rerun-if-env-changed=CUSTOM_FLAG\n"
                                "argo:include-dir=/tmp/out/gen_inc\n"
                                "argo:link-search=native=/opt/custom/lib\n"
                                "argo:link-search=/usr/local/lib\n"
                                "argo:link-lib=dylib=ssl\n"
                                "argo:link-lib=dylib=:thostmduserapi_se.so\n"
                                "argo:link-lib=static=my_archive\n"
                                "argo:link-lib=static=:libfoo.a\n"
                                "argo:link-lib=third_party/ctp/lib/thostmduserapi_se.so\n"
                                "argo:link-lib=z\n"
                                "argo:link-arg=-Wl,-rpath,$ORIGIN/lib\n"
                                "argo:link-flag=-Wl,--no-as-needed\n"
                                "argo:link-arg=\n"
                                "argo:pkg-config-path=/tmp/out/lib/pkgconfig\n"
                                "argo:define=GENERATED_VER=42\n"
                                "argo:flag=-Wno-deprecated-declarations\n"
                                "argo:warning=custom build notice\n"
                                "argo:bogus-key=123\n"
                                "argo:missing_equals\n";

        const auto parsed = argo::build::parse_build_script_directives(raw, "/proj");
        ctx.expect_eq(parsed.rerun_paths.size(), std::size_t{2}, "parsed 2 rerun-if-changed paths");
        if (parsed.rerun_paths.size() == 2) {
            ctx.expect_eq(parsed.rerun_paths[0].generic_string(),
                          std::string("/proj/assets/data.txt"),
                          "relative rerun path resolved against manifest_dir");
            ctx.expect_eq(parsed.rerun_paths[1].generic_string(), std::string("/abs/watched.cfg"),
                          "absolute rerun path preserved");
        }
        ctx.expect_eq(parsed.rerun_envs.size(), std::size_t{1}, "parsed 1 rerun-if-env-changed");
        ctx.expect_eq(parsed.include_dirs.size(), std::size_t{1}, "parsed 1 include-dir");
        ctx.expect_eq(parsed.link_search.size(), std::size_t{2}, "parsed 2 link-search paths");
        if (parsed.link_search.size() == 2) {
            ctx.expect_eq(parsed.link_search[0], std::string("/opt/custom/lib"),
                          "strips native= prefix from link-search");
            ctx.expect_eq(parsed.link_search[1], std::string("/usr/local/lib"),
                          "plain link-search preserved");
        }
        ctx.expect_eq(parsed.link_libs.size(), std::size_t{6}, "parsed 6 link-libs");
        if (parsed.link_libs.size() == 6) {
            ctx.expect_eq(parsed.link_libs[0], std::string("ssl"), "strips dylib= prefix");
            ctx.expect_eq(parsed.link_libs[1], std::string(":thostmduserapi_se.so"),
                          "strips dylib= prefix before colon-prefixed .so");
            ctx.expect_eq(parsed.link_libs[2], std::string("static=my_archive"),
                          "preserves static= qualifier");
            ctx.expect_eq(parsed.link_libs[3], std::string("static=:libfoo.a"),
                          "preserves static= qualifier with colon-prefixed archive");
            ctx.expect_eq(parsed.link_libs[4],
                          std::string("third_party/ctp/lib/thostmduserapi_se.so"),
                          "preserves direct library path");
            ctx.expect_eq(parsed.link_libs[5], std::string("z"), "bare link-lib preserved");
        }
        ctx.expect_eq(parsed.link_args.size(), std::size_t{2},
                      "parsed 2 link-args (ignoring empty link-arg)");
        ctx.expect_eq(parsed.pkg_config_paths.size(), std::size_t{1},
                      "parsed 1 pkg-config-path directive");
        if (!parsed.pkg_config_paths.empty()) {
            ctx.expect_eq(parsed.pkg_config_paths[0], std::string("/tmp/out/lib/pkgconfig"),
                          "argo:pkg-config-path value preserved");
        }
        if (parsed.link_args.size() == 2) {
            ctx.expect_eq(parsed.link_args[0], std::string("-Wl,-rpath,$ORIGIN/lib"),
                          "argo:link-arg parsed verbatim");
            ctx.expect_eq(parsed.link_args[1], std::string("-Wl,--no-as-needed"),
                          "argo:link-flag alias parsed verbatim");
        }
        ctx.expect_eq(parsed.defines.size(), std::size_t{1}, "parsed 1 define");
        ctx.expect_eq(parsed.flags.size(), std::size_t{1}, "parsed 1 flag");
        ctx.expect_eq(parsed.warnings.size(), std::size_t{3},
                      "1 explicit warning + 2 unknown directive warnings");
    }

    // 2. execute_build_script: env injection, incremental cache hit, file & env invalidation
    {
        const auto tmp = argo::test::TempDir::create("build-script");
        ctx.expect(tmp.has_value(), "created temp project");
        if (tmp) {
            const auto root = tmp->path();
            const auto script_bin = root / "target" / "debug" / "build" / "build_script";
            const auto cache_path = root / "target" / "debug" / "build" / ".build_script.cache";
            const auto out_dir = root / "target" / "debug" / "build" / "out";
            const auto watched_file = root / "input.txt";

            ctx.expect(argo::fs::create_directories(script_bin.parent_path()).has_value(),
                       "mkdir build dir");
            ctx.expect(argo::fs::write_text_file(script_bin, "fake-bin-v1").has_value(),
                       "wrote fake build_script");
            ctx.expect(argo::fs::write_text_file(watched_file, "v1").has_value(),
                       "wrote watched input.txt");

            argo::build::BuildScriptEnv env{
                .manifest_dir = root,
                .out_dir = out_dir,
                .pkg_name = "demo-pkg",
                .pkg_version = "0.2.0",
                .profile = "debug",
                .opt_level = 0,
                .debug = true,
                .target = "x86_64-unknown-linux-gnu",
                .toolchain = "clang",
            };

            MockBuildScriptRunner runner;
            runner.stdout_text = "argo:rerun-if-changed=input.txt\n"
                                 "argo:rerun-if-env-changed=MY_FEATURE\n"
                                 "argo:link-arg=-Wl,-rpath,$ORIGIN/lib\n"
                                 "argo:link-flag=-Wl,--as-needed\n"
                                 "argo:define=FROM_BUILD_SCRIPT=1\n"
                                 "argo:include-dir=" +
                                 out_dir.string() + "\n";

            std::map<std::string, std::string> extra_env = {{"MY_FEATURE", "off"}};

            // Run 1: cold miss -> executes script & writes cache
            const auto r1 =
                argo::build::execute_build_script(script_bin, cache_path, env, runner, extra_env);
            ctx.expect(r1.has_value() && r1->ran, "first execution runs build script");
            ctx.expect_eq(runner.recorded.size(), std::size_t{1}, "1 runner invocation");
            const auto out_exists = argo::fs::is_directory(out_dir);
            ctx.expect(out_exists.has_value() && *out_exists, "OUT_DIR created automatically");

            if (!runner.recorded.empty()) {
                const auto& spec = runner.recorded[0];
                ctx.expect(spec.capture_stderr_separately,
                           "uses capture_stderr_separately for build script");
                ctx.expect_eq(spec.env_overrides.at("OUT_DIR"), out_dir.string(),
                              "injects OUT_DIR");
                ctx.expect_eq(spec.env_overrides.at("ARGO_MANIFEST_DIR"), root.string(),
                              "injects ARGO_MANIFEST_DIR");
                ctx.expect_eq(spec.env_overrides.at("ARGO_PKG_NAME"), std::string("demo-pkg"),
                              "injects ARGO_PKG_NAME");
                ctx.expect_eq(spec.env_overrides.at("ARGO_PKG_VERSION"), std::string("0.2.0"),
                              "injects ARGO_PKG_VERSION");
                ctx.expect_eq(spec.env_overrides.at("ARGO_PROFILE"), std::string("debug"),
                              "injects ARGO_PROFILE");
                ctx.expect_eq(spec.env_overrides.at("ARGO_OPT_LEVEL"), std::string("0"),
                              "injects ARGO_OPT_LEVEL");
                ctx.expect_eq(spec.env_overrides.at("ARGO_DEBUG"), std::string("true"),
                              "injects ARGO_DEBUG");
                ctx.expect_eq(spec.env_overrides.at("ARGO_TARGET"),
                              std::string("x86_64-unknown-linux-gnu"), "injects ARGO_TARGET");
                ctx.expect_eq(spec.env_overrides.at("ARGO_TOOLCHAIN"), std::string("clang"),
                              "injects ARGO_TOOLCHAIN");
            }

            // Run 2: unchanged -> cache hit (ran == false, no subprocess)
            const auto r2 =
                argo::build::execute_build_script(script_bin, cache_path, env, runner, extra_env);
            ctx.expect(r2.has_value() && !r2->ran, "unchanged inputs hit build script cache");
            ctx.expect_eq(runner.recorded.size(), std::size_t{1}, "no new runner call on hit");
            if (r2) {
                ctx.expect_eq(r2->output.defines.size(), std::size_t{1},
                              "cached defines preserved");
                if (!r2->output.defines.empty()) {
                    ctx.expect_eq(r2->output.defines[0], std::string("FROM_BUILD_SCRIPT=1"),
                                  "cached define value exact");
                }
                ctx.expect_eq(r2->output.link_args.size(), std::size_t{2},
                              "cached link_args preserved");
                if (r2->output.link_args.size() == 2) {
                    ctx.expect_eq(r2->output.link_args[0], std::string("-Wl,-rpath,$ORIGIN/lib"),
                                  "cached link_args[0] exact");
                    ctx.expect_eq(r2->output.link_args[1], std::string("-Wl,--as-needed"),
                                  "cached link_args[1] exact");
                }
            }

            // Run 3: watched file changes -> invalidates cache and re-runs
            ctx.expect(argo::fs::write_text_file(watched_file, "v2-updated-content").has_value(),
                       "updated watched file");
            const auto r3 =
                argo::build::execute_build_script(script_bin, cache_path, env, runner, extra_env);
            ctx.expect(r3.has_value() && r3->ran, "watched file edit invalidates cache");
            ctx.expect_eq(runner.recorded.size(), std::size_t{2}, "re-ran after file change");

            // Run 4: watched env var changes -> invalidates cache and re-runs
            extra_env["MY_FEATURE"] = "on";
            const auto r4 =
                argo::build::execute_build_script(script_bin, cache_path, env, runner, extra_env);
            ctx.expect(r4.has_value() && r4->ran, "watched env change invalidates cache");
            ctx.expect_eq(runner.recorded.size(), std::size_t{3}, "re-ran after env change");

            // Run 5: script binary updated -> invalidates cache and re-runs
            ctx.expect(argo::fs::write_text_file(script_bin, "fake-bin-v2-rebuilt").has_value(),
                       "updated fake build_script binary");
            const auto r5 =
                argo::build::execute_build_script(script_bin, cache_path, env, runner, extra_env);
            ctx.expect(r5.has_value() && r5->ran, "rebuilt script binary invalidates cache");
            ctx.expect_eq(runner.recorded.size(), std::size_t{4}, "re-ran after binary change");
        }
    }

    // 3. Default watch mode (no rerun-if-* directives) & non-zero exit error propagation
    {
        const auto tmp = argo::test::TempDir::create("build-script-default");
        ctx.expect(tmp.has_value(), "created temp dir");
        if (tmp) {
            const auto root = tmp->path();
            ctx.expect(argo::fs::create_directories(root / "src").has_value(), "mkdir src");
            ctx.expect(argo::fs::write_text_file(root / "Argo.toml", "[package]\nname = \"a\"\n")
                           .has_value(),
                       "wrote Argo.toml");
            ctx.expect(argo::fs::write_text_file(root / "build.cpp", "int main(){}").has_value(),
                       "wrote build.cpp");
            ctx.expect(
                argo::fs::write_text_file(root / "src" / "main.cpp", "int main(){}").has_value(),
                "wrote src/main.cpp");

            const auto bin = root / "build_script";
            const auto cache = root / ".build_script.cache";
            ctx.expect(argo::fs::write_text_file(bin, "bin").has_value(), "wrote bin");

            argo::build::BuildScriptEnv env{
                .manifest_dir = root,
                .out_dir = root / "out",
                .pkg_name = "a",
                .pkg_version = "0.1.0",
                .cxx_compiler = "clang++-21",
                .c_compiler = "clang-21",
                .cxxflags = "-std=c++23 -stdlib=libc++ -O0 -g",
                .cflags = "-std=c17 -O0 -g",
                .stdlib = "libc++",
                .jobs = 4,
            };

            MockBuildScriptRunner runner;
            runner.stdout_text = "argo:define=DEFAULT_WATCH=1\n";

            const auto first = argo::build::execute_build_script(bin, cache, env, runner);
            ctx.expect(first.has_value() && first->ran, "default watch initial run");
            if (!runner.recorded.empty()) {
                const auto& env_map = runner.recorded[0].env_overrides;
                ctx.expect(env_map.contains("ARGO_CXX") && env_map.at("ARGO_CXX") == "clang++-21",
                           "ARGO_CXX injected into build.cpp env");
                ctx.expect(env_map.contains("ARGO_CC") && env_map.at("ARGO_CC") == "clang-21",
                           "ARGO_CC injected into build.cpp env");
                ctx.expect(env_map.contains("ARGO_STDLIB") && env_map.at("ARGO_STDLIB") == "libc++",
                           "ARGO_STDLIB injected into build.cpp env");
                ctx.expect(env_map.contains("ARGO_CXXFLAGS") &&
                               env_map.at("ARGO_CXXFLAGS").contains("-stdlib=libc++"),
                           "ARGO_CXXFLAGS injected with -stdlib=libc++");
                ctx.expect(env_map.contains("ARGO_JOBS") && env_map.at("ARGO_JOBS") == "4",
                           "ARGO_JOBS injected into build.cpp env");
            }
            const auto hit = argo::build::execute_build_script(bin, cache, env, runner);
            ctx.expect(hit.has_value() && !hit->ran, "default watch cache hit when unchanged");

            // Editing src/main.cpp invalidates default watch cache
            ctx.expect(
                argo::fs::write_text_file(root / "src" / "main.cpp", "int main() { return 0; }")
                    .has_value(),
                "modified src/main.cpp");
            const auto miss = argo::build::execute_build_script(bin, cache, env, runner);
            ctx.expect(miss.has_value() && miss->ran,
                       "default watch invalidates when src/main.cpp changes");

            // Non-zero exit fails and surfaces stderr
            MockBuildScriptRunner failing;
            failing.exit_code = 2;
            failing.stderr_text = "missing codegen schema\n";
            const auto fail_res =
                argo::build::execute_build_script(bin, root / ".fail.cache", env, failing);
            ctx.expect(!fail_res.has_value(), "non-zero exit returns std::unexpected");
            if (!fail_res) {
                ctx.expect(fail_res.error().find("missing codegen schema") != std::string::npos,
                           "error message includes build script stderr");
            }
            const auto cache_exists = argo::fs::exists(root / ".fail.cache");
            ctx.expect(cache_exists.has_value() && !*cache_exists,
                       "failed build script does not write cache file");
        }
    }

    // 4. Windows-style paths & `.lib` directives parse cleanly
    {
        const std::string win_raw = "argo:rerun-if-changed=assets\\schema.txt\r\n"
                                    "argo:link-search=native=C:\\sdk\\lib\r\n"
                                    "argo:link-lib=vendor\\sdk\\foo.lib\r\n"
                                    "argo:include-dir=C:\\sdk\\include\r\n";
        const auto parsed = argo::build::parse_build_script_directives(win_raw, "C:\\proj");
        ctx.expect_eq(parsed.rerun_paths.size(), std::size_t{1}, "parsed Windows rerun path");
        ctx.expect_eq(parsed.link_search.size(), std::size_t{1}, "parsed Windows link-search");
        if (!parsed.link_search.empty()) {
            ctx.expect_eq(parsed.link_search[0], std::string("C:\\sdk\\lib"),
                          "preserved Windows drive-letter link-search");
        }
        ctx.expect_eq(parsed.link_libs.size(), std::size_t{1}, "parsed Windows .lib link-lib");
        if (!parsed.link_libs.empty()) {
            ctx.expect_eq(parsed.link_libs[0], std::string("vendor\\sdk\\foo.lib"),
                          "preserved Windows relative .lib path");
        }
    }

    // 5. ARGO_PROFILE_DIR, ARGO_TARGET_DIR, ARGO_TARGET_OS, ARGO_TARGET_ARCH
    {
        const auto tmp = argo::test::TempDir::create("build-script-target-env");
        ctx.expect(tmp.has_value(), "created temp dir for target env tests");
        if (tmp) {
            const auto root = tmp->path();
            const auto bin = root / "build_script";
            ctx.expect(argo::fs::write_text_file(bin, "bin").has_value(), "wrote fake script bin");

            // 5a. Native host build with standard <target>/<profile>/build/<pkg>-<hash>/out layout
            {
                const auto target_dir = root / "target";
                const auto profile_dir = target_dir / "debug";
                const auto out_dir = profile_dir / "build" / "demo-12345678" / "out";

                argo::build::BuildScriptEnv env{
                    .manifest_dir = root,
                    .out_dir = out_dir,
                    .pkg_name = "demo",
                    .pkg_version = "0.1.0",
                    .profile = "debug",
                    .target = "",
                };

                MockBuildScriptRunner runner;
                const auto res =
                    argo::build::execute_build_script(bin, {}, env, runner);
                ctx.expect(res.has_value() && res->ran, "native build script executed");
                if (!runner.recorded.empty()) {
                    const auto& em = runner.recorded[0].env_overrides;
                    ctx.expect_eq(em.at("ARGO_PROFILE_DIR"), profile_dir.string(),
                                  "native ARGO_PROFILE_DIR derived from OUT_DIR");
                    ctx.expect_eq(em.at("ARGO_TARGET_DIR"), target_dir.string(),
                                  "native ARGO_TARGET_DIR derived from profile_dir");

#if defined(_WIN32)
                    ctx.expect_eq(em.at("ARGO_TARGET_OS"), std::string("windows"),
                                  "native ARGO_TARGET_OS == windows on Windows");
#elif defined(__APPLE__)
                    ctx.expect_eq(em.at("ARGO_TARGET_OS"), std::string("macos"),
                                  "native ARGO_TARGET_OS == macos on macOS");
#elif defined(__linux__)
                    ctx.expect_eq(em.at("ARGO_TARGET_OS"), std::string("linux"),
                                  "native ARGO_TARGET_OS == linux on Linux");
#endif

#if defined(__x86_64__) || defined(_M_X64) || defined(_M_AMD64)
                    ctx.expect_eq(em.at("ARGO_TARGET_ARCH"), std::string("x86_64"),
                                  "native ARGO_TARGET_ARCH == x86_64 on x64 host");
#elif defined(__aarch64__) || defined(_M_ARM64)
                    ctx.expect_eq(em.at("ARGO_TARGET_ARCH"), std::string("aarch64"),
                                  "native ARGO_TARGET_ARCH == aarch64 on arm64 host");
#endif
                }
            }

            // 5b. Cross-target Linux aarch64 build with <target>/<triple>/<profile>/build/<pkg>/out
            {
                const auto target_dir = root / "target";
                const auto profile_dir = target_dir / "aarch64-unknown-linux-gnu" / "release";
                const auto out_dir = profile_dir / "build" / "demo-12345678" / "out";

                argo::build::BuildScriptEnv env{
                    .manifest_dir = root,
                    .out_dir = out_dir,
                    .pkg_name = "demo",
                    .pkg_version = "0.1.0",
                    .profile = "release",
                    .opt_level = 3,
                    .debug = false,
                    .target = "aarch64-unknown-linux-gnu",
                };

                MockBuildScriptRunner runner;
                const auto res = argo::build::execute_build_script(bin, {}, env, runner);
                ctx.expect(res.has_value() && res->ran, "cross Linux build script executed");
                if (!runner.recorded.empty()) {
                    const auto& em = runner.recorded[0].env_overrides;
                    ctx.expect_eq(em.at("ARGO_PROFILE_DIR"), profile_dir.string(),
                                  "cross ARGO_PROFILE_DIR includes target triple");
                    ctx.expect_eq(em.at("ARGO_TARGET_DIR"), target_dir.string(),
                                  "cross ARGO_TARGET_DIR strips target triple");
                    ctx.expect_eq(em.at("ARGO_TARGET_OS"), std::string("linux"),
                                  "cross ARGO_TARGET_OS == linux");
                    ctx.expect_eq(em.at("ARGO_TARGET_ARCH"), std::string("aarch64"),
                                  "cross ARGO_TARGET_ARCH == aarch64");
                }
            }

            // 5c. Explicit Windows and macOS triples + explicit profile_dir/target_dir overrides
            {
                const auto custom_target = root / "custom-target";
                const auto custom_profile = custom_target / "custom-prof";

                argo::build::BuildScriptEnv win_env{
                    .manifest_dir = root,
                    .out_dir = root / "out_win",
                    .pkg_name = "demo",
                    .pkg_version = "0.1.0",
                    .target = "x86_64-pc-windows-msvc",
                    .profile_dir = custom_profile,
                    .target_dir = custom_target,
                };
                MockBuildScriptRunner win_runner;
                const auto win_res = argo::build::execute_build_script(bin, {}, win_env, win_runner);
                ctx.expect(win_res.has_value() && win_res->ran, "windows triple script executed");
                if (!win_runner.recorded.empty()) {
                    const auto& em = win_runner.recorded[0].env_overrides;
                    ctx.expect_eq(em.at("ARGO_PROFILE_DIR"), custom_profile.string(),
                                  "explicit profile_dir honored");
                    ctx.expect_eq(em.at("ARGO_TARGET_DIR"), custom_target.string(),
                                  "explicit target_dir honored");
                    ctx.expect_eq(em.at("ARGO_TARGET_OS"), std::string("windows"),
                                  "x86_64-pc-windows-msvc -> ARGO_TARGET_OS == windows");
                    ctx.expect_eq(em.at("ARGO_TARGET_ARCH"), std::string("x86_64"),
                                  "x86_64-pc-windows-msvc -> ARGO_TARGET_ARCH == x86_64");
                }

                argo::build::BuildScriptEnv mac_env{
                    .manifest_dir = root,
                    .out_dir = root / "out_mac",
                    .pkg_name = "demo",
                    .pkg_version = "0.1.0",
                    .target = "arm64-apple-darwin",
                };
                MockBuildScriptRunner mac_runner;
                const auto mac_res = argo::build::execute_build_script(bin, {}, mac_env, mac_runner);
                ctx.expect(mac_res.has_value() && mac_res->ran, "macos triple script executed");
                if (!mac_runner.recorded.empty()) {
                    const auto& em = mac_runner.recorded[0].env_overrides;
                    ctx.expect_eq(em.at("ARGO_TARGET_OS"), std::string("macos"),
                                  "arm64-apple-darwin -> ARGO_TARGET_OS == macos");
                    ctx.expect_eq(em.at("ARGO_TARGET_ARCH"), std::string("aarch64"),
                                  "arm64-apple-darwin -> ARGO_TARGET_ARCH == aarch64");
                }
            }
        }
    }

    return ctx.summary();
}
