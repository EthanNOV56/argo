import std;
import argo.test;
import argo.scanner;

int main() {
    argo::test::Context ctx;
    using argo::scanner::scan_module_deps;

    // 1. Standard C++23 module interface unit with dotted name and multiple imports
    {
        constexpr std::string_view kSrc = "export module argo.cmd.scaffold;\n"
                                          "\n"
                                          "import std;\n"
                                          "import argo.fs;\n"
                                          "export import argo.toml;\n"
                                          "\n"
                                          "export namespace argo::cmd {\n"
                                          "    int answer() { return 42; }\n"
                                          "}\n";
        const auto deps = scan_module_deps(kSrc);
        ctx.expect(deps.exported_module == "argo.cmd.scaffold",
                   "extracts dotted exported module name");
        ctx.expect(!deps.impl_module.has_value(), "interface unit has no impl_module");
        ctx.expect(!deps.is_partition, "primary interface is not a partition");
        ctx.expect_eq(deps.primary_module, std::string("argo.cmd.scaffold"),
                      "primary_module matches full module name");
        ctx.expect(!deps.has_conditional_import, "no conditional directives");
        ctx.expect_eq(deps.imports.size(), std::size_t{3}, "finds 3 imports incl. export import");
        if (deps.imports.size() == 3) {
            ctx.expect_eq(deps.imports[0], std::string("std"), "import[0] == std");
            ctx.expect_eq(deps.imports[1], std::string("argo.fs"), "import[1] == argo.fs");
            ctx.expect_eq(deps.imports[2], std::string("argo.toml"), "import[2] == argo.toml");
        }
    }

    // 2. Global module fragment (`module;`), implementation unit (`module foo;`), and `:private`
    {
        constexpr std::string_view kImpl = "module;\n"
                                           "#include <cstdio>\n"
                                           "module foo.bar;\n"
                                           "import std;\n"
                                           "import foo.util;\n"
                                           "module :private;\n";
        const auto deps = scan_module_deps(kImpl);
        ctx.expect(!deps.exported_module.has_value(), "impl unit has no exported_module");
        ctx.expect(deps.impl_module == "foo.bar",
                   "extracts impl_module while ignoring `module;` and `module :private;`");
        ctx.expect(!deps.is_partition, "impl unit is not a partition");
        ctx.expect_eq(deps.primary_module, std::string("foo.bar"),
                      "impl unit primary_module matches module name");
        ctx.expect(!deps.has_conditional_import, "plain #include is not conditional");
        ctx.expect_eq(deps.imports.size(), std::size_t{2}, "finds 2 imports in impl unit");
    }

    // 3. Comments, strings, raw strings, and char literal `'"'` must not fool the scanner!
    {
        constexpr std::string_view kTricky =
            "// export module fake_comment;\n"
            "/* import fake_block;\n"
            "   export module fake_block_mod; */\n"
            "export module real.mod;\n"
            "import std;\n"
            "constexpr char kQuote = '\"';\n"
            "constexpr const char* kStr = \"import fake_string;\";\n"
            "constexpr const char* kRaw = R\"raw(import fake_raw; export module nope;)raw\";\n"
            "import real.dep;\n";
        const auto deps = scan_module_deps(kTricky);
        ctx.expect(deps.exported_module == "real.mod", "ignores fake module in comments/strings");
        ctx.expect(!deps.is_partition, "real.mod is not a partition");
        ctx.expect_eq(deps.primary_module, std::string("real.mod"), "primary_module == real.mod");
        ctx.expect(!deps.has_conditional_import, "no conditionals in tricky literals test");
        ctx.expect_eq(deps.imports.size(), std::size_t{2}, "finds only real imports");
        if (deps.imports.size() == 2) {
            ctx.expect_eq(deps.imports[0], std::string("std"), "first real import");
            ctx.expect_eq(deps.imports[1], std::string("real.dep"),
                          "second real import after char literal '\"' and raw string");
        }
    }

    // 4. Duplicate imports are deduplicated; header units & tokens inside `{ ... }` are ignored
    {
        constexpr std::string_view kNoise = "import std;\n"
                                            "import <vector>;\n"
                                            "import \"legacy.hpp\";\n"
                                            "import math.vec;\n"
                                            "import std;\n"
                                            "import math.vec;\n"
                                            "\n"
                                            "int main() {\n"
                                            "    int module = 1;\n"
                                            "    int import = 2;\n"
                                            "    return module + import;\n"
                                            "}\n";
        const auto deps = scan_module_deps(kNoise);
        ctx.expect(!deps.exported_module.has_value(), "plain main.cpp exports no module");
        ctx.expect(!deps.impl_module.has_value(), "plain main.cpp has no impl_module");
        ctx.expect(!deps.is_partition, "plain main.cpp is not a partition");
        ctx.expect(deps.primary_module.empty(), "plain main.cpp has empty primary_module");
        ctx.expect(!deps.has_conditional_import, "plain main.cpp has no conditional imports");
        ctx.expect_eq(deps.imports.size(), std::size_t{2},
                      "deduplicates imports and ignores header units & function bodies");
        if (deps.imports.size() == 2) {
            ctx.expect_eq(deps.imports[0], std::string("std"), "dedup import[0]");
            ctx.expect_eq(deps.imports[1], std::string("math.vec"), "dedup import[1]");
        }
    }

    // 5. Interface module partition (`export module foo.bar:part;`) and partition import shorthand
    {
        constexpr std::string_view kIfacePart = "export module foo.bar:part;\n"
                                                "import std;\n"
                                                "import :helpers;\n"
                                                "export import :sub.api;\n"
                                                "import :helpers;\n"
                                                "\n"
                                                "export int compute() { return 7; }\n";
        const auto deps = scan_module_deps(kIfacePart);
        ctx.expect(deps.exported_module == "foo.bar:part", "interface partition exported_module");
        ctx.expect(!deps.impl_module.has_value(), "interface partition has no impl_module");
        ctx.expect(deps.is_partition, "interface partition sets is_partition = true");
        ctx.expect_eq(deps.primary_module, std::string("foo.bar"),
                      "interface partition extracts primary_module prefix");
        ctx.expect(!deps.has_conditional_import, "interface partition has no conditionals");
        ctx.expect_eq(deps.imports.size(), std::size_t{3},
                      "resolves and deduplicates partition shorthand imports");
        if (deps.imports.size() == 3) {
            ctx.expect_eq(deps.imports[0], std::string("std"), "part import[0] == std");
            ctx.expect_eq(deps.imports[1], std::string("foo.bar:helpers"),
                          "part import[1] resolves :helpers");
            ctx.expect_eq(deps.imports[2], std::string("foo.bar:sub.api"),
                          "part import[2] resolves dotted :sub.api");
        }
    }

    // 6. Dotted interface module partition (`export module foo.bar:sub.part;`)
    {
        constexpr std::string_view kDottedPart = "export module foo.bar:sub.part;\n"
                                                 "export import :core.types;\n";
        const auto deps = scan_module_deps(kDottedPart);
        ctx.expect(deps.exported_module == "foo.bar:sub.part", "dotted interface partition name");
        ctx.expect(deps.is_partition, "dotted interface partition is_partition == true");
        ctx.expect_eq(deps.primary_module, std::string("foo.bar"),
                      "dotted partition primary_module");
        ctx.expect_eq(deps.imports.size(), std::size_t{1}, "single partition import");
        if (deps.imports.size() == 1) {
            ctx.expect_eq(deps.imports[0], std::string("foo.bar:core.types"),
                          "dotted partition resolves :core.types against primary_module");
        }
    }

    // 7. Internal module partition (`module foo.bar:impl_part;`)
    {
        constexpr std::string_view kInternalPart = "module;\n"
                                                   "#include <cstdint>\n"
                                                   "module foo.bar:impl_part;\n"
                                                   "import std;\n"
                                                   "import :detail.math;\n"
                                                   "int internal_helper() { return 1; }\n";
        const auto deps = scan_module_deps(kInternalPart);
        ctx.expect(!deps.exported_module.has_value(), "internal partition has no exported_module");
        ctx.expect(deps.impl_module == "foo.bar:impl_part", "internal partition sets impl_module");
        ctx.expect(deps.is_partition, "internal partition sets is_partition = true");
        ctx.expect_eq(deps.primary_module, std::string("foo.bar"),
                      "internal partition primary_module == foo.bar");
        ctx.expect(!deps.has_conditional_import, "internal partition has no conditionals");
        ctx.expect_eq(deps.imports.size(), std::size_t{2}, "internal partition finds 2 imports");
        if (deps.imports.size() == 2) {
            ctx.expect_eq(deps.imports[0], std::string("std"), "internal import[0] == std");
            ctx.expect_eq(deps.imports[1], std::string("foo.bar:detail.math"),
                          "internal import[1] resolves :detail.math");
        }
    }

    // 8. Primary module re-exporting partitions + private module fragment preservation
    {
        constexpr std::string_view kPrimaryWithParts = "export module my.lib;\n"
                                                       "export import :api;\n"
                                                       "export import :sub.types;\n"
                                                       "import :impl_part;\n"
                                                       "export void public_fn();\n"
                                                       "module :private;\n"
                                                       "void public_fn() {}\n";
        const auto deps = scan_module_deps(kPrimaryWithParts);
        ctx.expect(deps.exported_module == "my.lib", "primary module exported_module preserved");
        ctx.expect(!deps.impl_module.has_value(), "`module :private;` does not set impl_module");
        ctx.expect(!deps.is_partition, "`module :private;` does not set is_partition");
        ctx.expect_eq(deps.primary_module, std::string("my.lib"), "primary_module preserved");
        ctx.expect(!deps.has_conditional_import, "no conditional directives");
        ctx.expect_eq(deps.imports.size(), std::size_t{3}, "3 resolved partition imports");
        if (deps.imports.size() == 3) {
            ctx.expect_eq(deps.imports[0], std::string("my.lib:api"), "re-exported :api");
            ctx.expect_eq(deps.imports[1], std::string("my.lib:sub.types"),
                          "re-exported :sub.types");
            ctx.expect_eq(deps.imports[2], std::string("my.lib:impl_part"), "imported :impl_part");
        }
    }

    // 9. Standalone `module;` and `module :private;` must NOT set impl_module or is_partition
    {
        constexpr std::string_view kBareFragments = "module;\n"
                                                    "#include <cstddef>\n"
                                                    "module :private;\n";
        const auto deps = scan_module_deps(kBareFragments);
        ctx.expect(!deps.exported_module.has_value(), "bare fragments have no exported_module");
        ctx.expect(!deps.impl_module.has_value(), "bare `module;` / `:private;` set no impl");
        ctx.expect(!deps.is_partition, "bare fragments set is_partition = false");
        ctx.expect(deps.primary_module.empty(), "bare fragments leave primary_module empty");
        ctx.expect(!deps.has_conditional_import, "bare fragments have no conditionals");
    }

    // 10. Preprocessor conditionals (`#if`, `#ifdef`, `#ifndef`, `#elif`) around module/imports
    {
        constexpr std::string_view kCondIfdef = "export module net.sock;\n"
                                                "import std;\n"
                                                "#ifdef __linux__\n"
                                                "import net.epoll;\n"
                                                "#elif defined(__APPLE__)\n"
                                                "import net.kqueue;\n"
                                                "#else\n"
                                                "import net.poll;\n"
                                                "#endif\n"
                                                "export void poll_once() {}\n";
        const auto deps = scan_module_deps(kCondIfdef);
        ctx.expect(deps.has_conditional_import, "#ifdef/#elif around imports sets flag");
        ctx.expect(deps.exported_module == "net.sock", "still extracts exported_module");
        ctx.expect_eq(deps.imports.size(), std::size_t{4}, "still collects all visible imports");
    }

    {
        constexpr std::string_view kCondBeforeModule = "module;\n"
                                                       "  #  if defined(_WIN32)\n"
                                                       "#include <windows.h>\n"
                                                       "  #  endif\n"
                                                       "export module sys.os;\n"
                                                       "import std;\n";
        const auto deps = scan_module_deps(kCondBeforeModule);
        ctx.expect(deps.has_conditional_import, "indented `#  if` before module decl sets flag");
        ctx.expect(deps.exported_module == "sys.os", "still extracts sys.os");
    }

    {
        constexpr std::string_view kCondIfndef = "/* header note */ #ifndef DISABLE_FAST\n"
                                                 "import fast.path;\n"
                                                 "#endif\n"
                                                 "int main() { return 0; }\n";
        const auto deps = scan_module_deps(kCondIfndef);
        ctx.expect(deps.has_conditional_import,
                   "`#ifndef` after leading block comment sets conditional flag");
        ctx.expect_eq(deps.imports.size(), std::size_t{1}, "extracts fast.path");
    }

    // 11. Comments, strings, raw strings, `#define`/`#warning`, digit separators, and body/late
    //     `#ifdef` must NOT trigger false positives for `has_conditional_import`!
    {
        constexpr std::string_view kNoFalsePositives =
            "// #ifdef FAKE_LINE_COMMENT\n"
            "// spliced comment \\\n"
            "#if 1\n"
            "/*\n"
            "#ifdef FAKE_BLOCK_COMMENT\n"
            "#ifndef FAKE_BLOCK_2\n"
            "#elif 1\n"
            "*/\n"
            "module;\n"
            "#define MULTILINE_MACRO \\\n"
            "    42\n"
            "#warning don't panic\n"
            "#include <cstdint>\n"
            "export module clean.mod;\n"
            "import std;\n"
            "\n"
            "export constexpr int kMillion = 1'000'000;\n"
            "export constexpr const char* kStr = \"\\n#ifdef FAKE_IN_STRING\\n\";\n"
            "export constexpr const char* kRaw = R\"tag(\n"
            "#ifndef FAKE_IN_RAW\n"
            "#elif 1\n"
            "import fake.raw;\n"
            ")tag\";\n"
            "export constexpr const char8_t* kU8Raw = u8R\"(\n"
            "#ifdef FAKE_IN_U8_RAW\n"
            ")\";\n"
            "\n"
            "export int run() {\n"
            "#ifdef DEBUG\n"
            "    return 1;\n"
            "#else\n"
            "    return 0;\n"
            "#endif\n"
            "}\n"
            "\n"
            "#ifdef ENABLE_EXTRA_API\n"
            "export int extra_api() { return 99; }\n"
            "#endif\n"
            "\n"
            "module :private;\n"
            "#ifdef PRIVATE_DEBUG\n"
            "void private_helper() {}\n"
            "#endif\n";
        const auto deps = scan_module_deps(kNoFalsePositives);
        ctx.expect(deps.exported_module == "clean.mod", "extracts clean.mod");
        ctx.expect(!deps.impl_module.has_value(), "no impl_module in clean.mod");
        ctx.expect(!deps.is_partition, "clean.mod is not a partition");
        ctx.expect_eq(deps.primary_module, std::string("clean.mod"), "primary_module == clean.mod");
        ctx.expect(!deps.has_conditional_import,
                   "comments, strings, raw strings, body/late/private #ifdef do not trigger flag");
        ctx.expect_eq(deps.imports.size(), std::size_t{1}, "only real std import");
        if (deps.imports.size() == 1) {
            ctx.expect_eq(deps.imports[0], std::string("std"), "import[0] == std");
        }
    }

    return ctx.summary();
}
