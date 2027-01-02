import std;
import argo.build.ops;
import argo.compdb;
import argo.fs;
import argo.process;
import argo.test;
import argo.test.support;
import argo.toolchain;
import argo.toolchain.msvc;
import argo.toolchain.test_support;

using argo::test::FakeProcessRunner;
using argo::test::has_arg;
using argo::test::make_fake_clang_toolchain;
using argo::test::write_minimal_project;

int main() {
    argo::test::Context ctx;

    // 1. JSON escaping unit tests
    ctx.expect_eq(argo::compdb::json_quote("hello"), std::string("\"hello\""), "plain string");
    ctx.expect_eq(argo::compdb::json_quote("a\"b\\c\n\t"), std::string("\"a\\\"b\\\\c\\n\\t\""),
                  "escapes quotes, backslash, newline, tab");

    // 2. Formatting multiple compile commands
    {
        const std::vector<argo::compdb::CompileCommand> entries = {
            argo::compdb::CompileCommand{
                .directory = "/repo",
                .file = "/repo/src/main.cpp",
                .arguments = {"clang++-21", "-std=c++23", "-DFOO=\"bar\"", "-c",
                              "/repo/src/main.cpp"},
            },
        };
        const auto json = argo::compdb::format_compile_commands(entries);
        ctx.expect(json.starts_with("[\n"), "starts with JSON array");
        ctx.expect(json.contains("\"directory\": \"/repo\""), "contains directory");
        ctx.expect(json.contains("\"file\": \"/repo/src/main.cpp\""), "contains file");
        ctx.expect(json.contains("\"-DFOO=\\\"bar\\\"\""), "escapes embedded quotes in args");
    }

    // 3. End-to-end `generate_compdb` on a multi-module project with tests & [build] flags
    {
        auto tmp = argo::test::TempDir::create("compdb_test");
        ctx.expect(tmp.has_value(), "TempDir created for compdb_test");
        if (tmp) {
            const auto proj = tmp->path() / "ide_app";
            ctx.expect(write_minimal_project(proj, "ide_app", false).has_value(),
                       "scaffold ide_app");
            ctx.expect(argo::fs::write_text_file(
                           proj / "Argo.toml",
                           "[package]\nname = \"ide_app\"\nversion = \"0.1.0\"\n"
                           "[build]\nflags = [\"-Wall\"]\ndefines = [\"ENABLE_LOG=1\"]\n")
                           .has_value(),
                       "write Argo.toml with [build]");
            ctx.expect(argo::fs::write_text_file(
                           proj / "src" / "math.cppm",
                           "export module ide.math;\nexport int sq(int x) { return x * x; }\n")
                           .has_value(),
                       "write math.cppm");
            ctx.expect(argo::fs::write_text_file(
                           proj / "src" / "main.cpp",
                           "import std;\nimport ide.math;\nint main() { return sq(0); }\n")
                           .has_value(),
                       "write main.cpp");
            ctx.expect(argo::fs::create_directories(proj / "tests").has_value(), "create tests/");
            ctx.expect(argo::fs::write_text_file(
                           proj / "tests" / "math_test.cpp",
                           "import ide.math;\nint main() { return sq(2) == 4 ? 0 : 1; }\n")
                           .has_value(),
                       "write math_test.cpp");

            const auto fake_tc = make_fake_clang_toolchain();
            FakeProcessRunner fake;
            const auto out_json = proj / "compile_commands.json";
            const auto res = argo::build::generate_compdb(
                proj, argo::toolchain::BuildProfile::Debug, out_json, fake_tc, fake, 2);
            ctx.expect(res.has_value(), "generate_compdb succeeds");

            const auto content = argo::fs::read_text_file(out_json);
            ctx.expect(content.has_value(), "compile_commands.json written");
            if (content) {
                ctx.expect(content->contains("math.cppm"), "compdb includes math.cppm");
                ctx.expect(content->contains("main.cpp"), "compdb includes main.cpp");
                ctx.expect(content->contains("math_test.cpp"),
                           "compdb includes tests/math_test.cpp");
                ctx.expect(content->contains("-Wall"), "compdb includes [build].flags");
                ctx.expect(content->contains("-DENABLE_LOG=1"), "compdb includes [build].defines");
                ctx.expect(content->contains("-fmodule-file=ide.math="),
                           "compdb includes -fmodule-file mapping for clangd");
            }
        }
    }

    // 4. `write_compile_commands_if_changed` writes only when absent or modified
    {
        auto tmp = argo::test::TempDir::create("compdb_if_changed");
        ctx.expect(tmp.has_value(), "TempDir created for write_compile_commands_if_changed");
        if (tmp) {
            const auto out_path = tmp->path() / "compile_commands.json";
            std::vector<argo::compdb::CompileCommand> entries = {
                argo::compdb::CompileCommand{
                    .directory = tmp->path(),
                    .file = tmp->path() / "src" / "main.cpp",
                    .arguments = {"clang++-21", "-std=c++23", "-c", "src/main.cpp"},
                },
            };

            const auto first = argo::compdb::write_compile_commands_if_changed(out_path, entries);
            ctx.expect(first.has_value() && *first, "first write returns true");

            const auto second = argo::compdb::write_compile_commands_if_changed(out_path, entries);
            ctx.expect(second.has_value() && !*second,
                       "second identical write returns false (already up to date)");

            entries[0].arguments.push_back("-O2");
            const auto third = argo::compdb::write_compile_commands_if_changed(out_path, entries);
            ctx.expect(third.has_value() && *third, "modified entries write returns true");

            const auto updated = argo::fs::read_text_file(out_path);
            ctx.expect(updated.has_value() && updated->contains("\"-O2\""),
                       "updated compile_commands.json contains new flag");

            // Writing into a non-existent nested parent directory (e.g. fresh `target/debug/`)
            // creates parent directories automatically.
            const auto nested_out = tmp->path() / "target" / "debug" / "compile_commands.json";
            const auto nested_w = argo::compdb::write_compile_commands(nested_out, entries);
            ctx.expect(nested_w.has_value(),
                       "write_compile_commands creates missing parent directories");
            const auto nested_out2 =
                tmp->path() / "target" / "release" / "compile_commands.json";
            const auto nested_w2 =
                argo::compdb::write_compile_commands_if_changed(nested_out2, entries);
            ctx.expect(nested_w2.has_value() && *nested_w2,
                       "write_compile_commands_if_changed creates missing parent directories");
        }
    }

    // 5. `BuildExecOptions::sync_compdb` syncs root `compile_commands.json` on check & build
    {
        auto tmp = argo::test::TempDir::create("compdb_sync_test");
        ctx.expect(tmp.has_value(), "TempDir created for compdb_sync_test");
        if (tmp) {
            const auto proj = tmp->path() / "sync_app";
            ctx.expect(write_minimal_project(proj, "sync_app", false).has_value(),
                       "scaffold sync_app");
            ctx.expect(argo::fs::write_text_file(
                           proj / "src" / "util.cppm",
                           "export module sync.util;\nexport int val() { return 7; }\n")
                           .has_value(),
                       "write util.cppm");
            ctx.expect(argo::fs::write_text_file(
                           proj / "src" / "main.cpp",
                           "import std;\nimport sync.util;\nint main() { return val() - 7; }\n")
                           .has_value(),
                       "write main.cpp");

            const auto fake_tc = make_fake_clang_toolchain();
            FakeProcessRunner fake;
            const auto root_compdb = proj / "compile_commands.json";

            // Default `sync_compdb = false` does not create root compile_commands.json.
            argo::build::BuildExecOptions no_sync;
            const auto chk_no_sync = argo::build::check_project(
                proj, argo::toolchain::BuildProfile::Debug, fake_tc, fake, 2, no_sync);
            ctx.expect(chk_no_sync.has_value(), "check_project without sync_compdb succeeds");
            const auto exists_before = argo::fs::exists(root_compdb);
            ctx.expect(exists_before.has_value() && !*exists_before,
                       "root compile_commands.json not created when sync_compdb is false");

            // `sync_compdb = true` with `check_project` writes root compile_commands.json.
            argo::build::BuildExecOptions sync_exec;
            sync_exec.sync_compdb = true;
            const auto chk_sync = argo::build::check_project(
                proj, argo::toolchain::BuildProfile::Debug, fake_tc, fake, 2, sync_exec);
            ctx.expect(chk_sync.has_value(), "check_project with sync_compdb succeeds");
            const auto content_after_check = argo::fs::read_text_file(root_compdb);
            ctx.expect(content_after_check.has_value(),
                       "check_project with sync_compdb generated compile_commands.json");
            if (content_after_check) {
                ctx.expect(content_after_check->contains("util.cppm"),
                           "synced compdb from check includes util.cppm");
                ctx.expect(content_after_check->contains("-fmodule-file=sync.util="),
                           "synced compdb from check includes -fmodule-file mapping");
            }

            // `sync_compdb = true` with `build_project` also regenerates root compile_commands.json,
            // including tests/ and benches/ entries with automatic `-I<proj>/src`.
            ctx.expect(argo::fs::create_directories(proj / "tests").has_value(), "mkdir tests");
            ctx.expect(argo::fs::create_directories(proj / "benches").has_value(), "mkdir benches");
            ctx.expect(argo::fs::write_text_file(proj / "src" / "local_hdr.hpp",
                                                 "#pragma once\ninline int kLocal = 42;\n")
                           .has_value(),
                       "write src/local_hdr.hpp");
            ctx.expect(argo::fs::write_text_file(
                           proj / "tests" / "unit_t.cpp",
                           "#include \"local_hdr.hpp\"\nint main() { return kLocal - 42; }\n")
                           .has_value(),
                       "write tests/unit_t.cpp");
            ctx.expect(argo::fs::write_text_file(
                           proj / "benches" / "bench_b.cpp",
                           "#include \"local_hdr.hpp\"\nint main() { return kLocal - 42; }\n")
                           .has_value(),
                       "write benches/bench_b.cpp");

            ctx.expect(argo::fs::remove_all(root_compdb).has_value(),
                       "removed compile_commands.json before build_project sync check");
            const auto build_sync = argo::build::build_project(
                proj, argo::toolchain::BuildProfile::Debug, fake_tc, fake, 2, sync_exec);
            ctx.expect(build_sync.has_value(), "build_project with sync_compdb succeeds");
            const auto content_after_build = argo::fs::read_text_file(root_compdb);
            ctx.expect(content_after_build.has_value() &&
                           content_after_build->contains("util.cppm") &&
                           content_after_build->contains("main.cpp") &&
                           content_after_build->contains("unit_t.cpp") &&
                           content_after_build->contains("bench_b.cpp") &&
                           content_after_build->contains(
                               argo::compdb::json_quote("-I" + (proj / "src").string())),
                       "build_project compdb includes tests/, benches/, and -I<proj>/src");
        }
    }

    // 6. MSVC clangd BMI flag sanitization (unit tests + MsvcToolchain compdb integration)
    {
        const std::vector<std::string> raw_msvc_args = {
            R"(C:\VS\bin\cl.exe)",
            "/nologo",
            "/c",
            "/TP",
            "/std:c++23preview",
            "/utf-8",
            "/EHsc",
            "/permissive-",
            "/Iinclude",
            "/external:W0",
            "/external:I",
            R"(C:\ext\inc)",
            "/DENABLE_LOG=1",
            "/interface",
            "/internalPartition",
            "/ifcOnly",
            "/ifcOutput",
            R"(target\debug\ifc\math.ifc)",
            "/ifcOutput:target/debug/ifc/alt.ifc",
            "/reference",
            R"(std=target\debug\std\std.ifc)",
            "-reference:math=target/debug/ifc/math.ifc",
            "/ifcSearchDir",
            "target/debug/ifc",
            "/ifcSearchDir:target/debug/ifc2",
            "/sourceDependencies",
            R"(target\debug\obj\math.dep.json)",
            "/sourceDependencies:target/debug/obj/alt.dep.json",
            "/Fo" R"(target\debug\obj\math.obj)",
            R"(src\math.cppm)",
        };

        const auto cleaned = argo::compdb::sanitize_msvc_args_for_clangd(raw_msvc_args);
        ctx.expect(has_arg(cleaned, R"(C:\VS\bin\cl.exe)"), "preserves cl.exe");
        ctx.expect(has_arg(cleaned, "/std:c++23preview"), "preserves /std:c++23preview");
        ctx.expect(has_arg(cleaned, "/utf-8") && has_arg(cleaned, "/EHsc") &&
                       has_arg(cleaned, "/permissive-"),
                   "preserves baseline MSVC flags");
        ctx.expect(has_arg(cleaned, "/Iinclude") && has_arg(cleaned, "/external:I") &&
                       has_arg(cleaned, R"(C:\ext\inc)") && has_arg(cleaned, "/DENABLE_LOG=1"),
                   "preserves includes, external includes, and defines");
        ctx.expect(has_arg(cleaned, R"(src\math.cppm)"), "preserves source file");

        ctx.expect(!has_arg(cleaned, "/interface"), "strips /interface");
        ctx.expect(!has_arg(cleaned, "/internalPartition"), "strips /internalPartition");
        ctx.expect(!has_arg(cleaned, "/ifcOnly"), "strips /ifcOnly");
        ctx.expect(!has_arg(cleaned, "/ifcOutput") &&
                       !has_arg(cleaned, R"(target\debug\ifc\math.ifc)") &&
                       !has_arg(cleaned, "/ifcOutput:target/debug/ifc/alt.ifc"),
                   "strips /ifcOutput forms and argument");
        ctx.expect(!has_arg(cleaned, "/reference") &&
                       !has_arg(cleaned, R"(std=target\debug\std\std.ifc)") &&
                       !has_arg(cleaned, "-reference:math=target/debug/ifc/math.ifc"),
                   "strips /reference forms and argument");
        ctx.expect(!has_arg(cleaned, "/ifcSearchDir") &&
                       !has_arg(cleaned, "target/debug/ifc") &&
                       !has_arg(cleaned, "/ifcSearchDir:target/debug/ifc2"),
                   "strips /ifcSearchDir forms and argument");
        ctx.expect(!has_arg(cleaned, "/sourceDependencies") &&
                       !has_arg(cleaned, R"(target\debug\obj\math.dep.json)") &&
                       !has_arg(cleaned, "/sourceDependencies:target/debug/obj/alt.dep.json"),
                   "strips /sourceDependencies forms and argument");

        // `format_compile_commands` automatically sanitizes MSVC `cl.exe` entries
        // while keeping `clang++` / `clang-cl` module flags intact
        const std::vector<argo::compdb::CompileCommand> mixed_entries = {
            argo::compdb::CompileCommand{
                .directory = R"(C:\repo)",
                .file = R"(C:\repo\src\math.cppm)",
                .arguments = raw_msvc_args,
            },
            argo::compdb::CompileCommand{
                .directory = R"(C:\repo)",
                .file = R"(C:\repo\src\main.cpp)",
                .arguments = {R"(C:\LLVM\bin\clang-cl.exe)", "/std:c++23preview", "-Xclang",
                              "-fmodule-file=math=math.pcm", "/c", "src/main.cpp"},
            },
        };
        const auto formatted = argo::compdb::format_compile_commands(mixed_entries);
        ctx.expect(!formatted.contains("\"/interface\""),
                   "format_compile_commands strips /interface from cl.exe entry");
        ctx.expect(!formatted.contains("\"/ifcOutput\""),
                   "format_compile_commands strips /ifcOutput from cl.exe entry");
        ctx.expect(!formatted.contains("\"/reference\""),
                   "format_compile_commands strips /reference from cl.exe entry");
        ctx.expect(!formatted.contains("\"/sourceDependencies\""),
                   "format_compile_commands strips /sourceDependencies from cl.exe entry");
        ctx.expect(formatted.contains("\"/std:c++23preview\""),
                   "format_compile_commands keeps /std:c++23preview");
        ctx.expect(formatted.contains("-fmodule-file=math=math.pcm"),
                   "format_compile_commands leaves clang-cl module flags untouched");

        // End-to-end `generate_compdb` using MsvcToolchain
        auto tmp = argo::test::TempDir::create("compdb_msvc_test");
        ctx.expect(tmp.has_value(), "TempDir created for compdb_msvc_test");
        if (tmp) {
            const auto proj = tmp->path() / "msvc_ide_app";
            ctx.expect(write_minimal_project(proj, "msvc_ide_app", false).has_value(),
                       "scaffold msvc_ide_app");
            ctx.expect(argo::fs::write_text_file(
                           proj / "Argo.toml",
                           "[package]\nname = \"msvc_ide_app\"\nversion = \"0.1.0\"\n"
                           "[build]\ndefines = [\"MSVC_IDE=1\"]\n")
                           .has_value(),
                       "write Argo.toml for MSVC compdb");
            ctx.expect(argo::fs::write_text_file(
                           proj / "src" / "math.cppm",
                           "export module msvc.math;\nexport int sq(int x) { return x * x; }\n")
                           .has_value(),
                       "write math.cppm");
            ctx.expect(argo::fs::write_text_file(
                           proj / "src" / "main.cpp",
                           "import std;\nimport msvc.math;\nint main() { return sq(0); }\n")
                           .has_value(),
                       "write main.cpp");

            argo::toolchain::MsvcConfig msvc_cfg;
            msvc_cfg.compiler = R"(C:\VS\bin\cl.exe)";
            msvc_cfg.linker = R"(C:\VS\bin\link.exe)";
            msvc_cfg.archiver = R"(C:\VS\bin\lib.exe)";
            msvc_cfg.std_ixx = R"(C:\VS\modules\std.ixx)";
            msvc_cfg.msvc_version = "14.50.35717";
            const argo::toolchain::MsvcToolchain msvc_tc(msvc_cfg);

            FakeProcessRunner fake;
            const auto out_json = proj / "compile_commands.json";
            const auto res = argo::build::generate_compdb(
                proj, argo::toolchain::BuildProfile::Debug, out_json, msvc_tc, fake, 2);
            ctx.expect(res.has_value(), "generate_compdb with MsvcToolchain succeeds");

            const auto content = argo::fs::read_text_file(out_json);
            ctx.expect(content.has_value(), "MSVC compile_commands.json written");
            if (content) {
                ctx.expect(content->contains("math.cppm") && content->contains("main.cpp"),
                           "MSVC compdb includes math.cppm and main.cpp");
                ctx.expect(content->contains("/std:c++23preview") &&
                               content->contains("/DMSVC_IDE=1"),
                           "MSVC compdb retains /std:c++23preview and defines");
                ctx.expect(!content->contains("\"/interface\"") &&
                               !content->contains("\"/ifcOutput\"") &&
                               !content->contains("\"/reference\"") &&
                               !content->contains("\"/sourceDependencies\""),
                           "MSVC compdb strips clangd-incompatible MSVC BMI flags");
            }
        }
    }

    return ctx.summary();
}
