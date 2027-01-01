import std;
import argo.build;
import argo.cmd.scaffold;
import argo.compdb;
import argo.fs;
import argo.process;
import argo.test;
import argo.toolchain;

namespace {

class ThreadSafeFakeRunner final : public argo::process::ProcessRunner {
  public:
    std::mutex mtx;
    std::vector<argo::process::CommandSpec> recorded;

    [[nodiscard]] std::expected<argo::process::ProcessResult, std::string>
    run(const argo::process::CommandSpec& spec) override {
        std::scoped_lock lock(mtx);
        recorded.push_back(spec);
        return argo::process::ProcessResult{0, {}};
    }
};

} // namespace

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
            ctx.expect(argo::cmd::new_project(proj, argo::cmd::ProjectKind::Bin).has_value(),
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

            const argo::toolchain::ClangToolchain fake_tc(argo::toolchain::ClangConfig{
                "clang++-21", "/usr/lib/llvm-21/share/libc++/v1/std.cppm", "", false});
            ThreadSafeFakeRunner fake;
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
        }
    }

    // 5. `BuildExecOptions::sync_compdb` syncs root `compile_commands.json` on check & build
    {
        auto tmp = argo::test::TempDir::create("compdb_sync_test");
        ctx.expect(tmp.has_value(), "TempDir created for compdb_sync_test");
        if (tmp) {
            const auto proj = tmp->path() / "sync_app";
            ctx.expect(argo::cmd::new_project(proj, argo::cmd::ProjectKind::Bin).has_value(),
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

            const argo::toolchain::ClangToolchain fake_tc(argo::toolchain::ClangConfig{
                "clang++-21", "/usr/lib/llvm-21/share/libc++/v1/std.cppm", "", false});
            ThreadSafeFakeRunner fake;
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
                           content_after_build->contains("-I" + (proj / "src").string()),
                       "build_project compdb includes tests/, benches/, and -I<proj>/src");
        }
    }

    return ctx.summary();
}
