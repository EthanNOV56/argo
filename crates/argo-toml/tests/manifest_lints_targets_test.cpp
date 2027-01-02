import std;
import argo.test;
import argo.manifest;

int main() {
    argo::test::Context ctx;

    // 11. Issue #10: Declarative [lints], [lints.cxx], [lints.clippy], [workspace.lints.*],
    //     lints_to_cxx_flags, clippy_preset_checks, and strict validation
    {
        constexpr std::string_view kLintsManifest =
            "[package]\n"
            "name = \"linted-app\"\n"
            "version = \"0.1.0\"\n"
            "\n"
            "[lints.cxx]\n"
            "all = \"warn\"\n"
            "extra = \"warn\"\n"
            "pedantic = \"warn\"\n"
            "shadow = \"deny\"\n"
            "conversion = \"deny\"\n"
            "sign-conversion = \"deny\"\n"
            "dangling = \"deny\"\n"
            "unused-parameter = \"allow\"\n"
            "\n"
            "[lints.clippy]\n"
            "preset = \"recommended\"\n"
            "checks = [\"modernize-use-nullptr\", \"-misc-const-correctness\"]\n";

        const auto res = argo::manifest::parse_manifest(kLintsManifest);
        ctx.expect(res.has_value(), "[lints.cxx] and [lints.clippy] manifest parses cleanly");
        if (res) {
            ctx.expect(res->warnings.empty(),
                       "valid [lints.cxx] and [lints.clippy] emit zero unknown-key warnings");
            ctx.expect(!res->lints.workspace, "lints.workspace defaults to false");
            ctx.expect_eq(res->lints.cxx.size(), std::size_t{8}, "8 cxx lint rules parsed");
            ctx.expect_eq(res->lints.cxx.at("all"), std::string("warn"), "cxx.all == warn");
            ctx.expect_eq(res->lints.cxx.at("conversion"), std::string("deny"),
                          "cxx.conversion == deny");
            ctx.expect_eq(res->lints.cxx.at("unused-parameter"), std::string("allow"),
                          "cxx.unused-parameter == allow");
            ctx.expect_eq(res->lints.clippy_preset, std::string("recommended"),
                          "clippy.preset == recommended");
            ctx.expect(res->lints.clippy_checks ==
                           std::vector<std::string>{"modernize-use-nullptr",
                                                    "-misc-const-correctness"},
                       "clippy.checks parsed");

            const auto flags = argo::manifest::lints_to_cxx_flags(res->lints);
            const auto has_flag = [&flags](std::string_view f) {
                return std::ranges::find(flags, f) != flags.end();
            };
            ctx.expect(has_flag("-Wall"), "lints_to_cxx_flags emits -Wall");
            ctx.expect(has_flag("-Wextra"), "lints_to_cxx_flags emits -Wextra");
            ctx.expect(has_flag("-Wpedantic"), "lints_to_cxx_flags emits -Wpedantic");
            ctx.expect(!has_flag("-Werror"),
                       "warn-only groups do not emit global -Werror");
            ctx.expect(has_flag("-Werror=shadow"), "lints_to_cxx_flags emits -Werror=shadow");
            ctx.expect(has_flag("-Werror=conversion"),
                       "lints_to_cxx_flags emits -Werror=conversion");
            ctx.expect(has_flag("-Werror=sign-conversion"),
                       "lints_to_cxx_flags emits -Werror=sign-conversion");
            ctx.expect(has_flag("-Werror=dangling"), "lints_to_cxx_flags emits -Werror=dangling");
            ctx.expect(has_flag("-Wno-unused-parameter"),
                       "lints_to_cxx_flags emits -Wno-unused-parameter");
        }

        // Warning-group deny (`all`, `extra`, `pedantic`) emits `-W<group>` + single `-Werror`,
        // and specific `-Wno-<name>` comes after `-Wall` so overrides work.
        {
            argo::manifest::LintsConfig lc;
            lc.cxx = {
                {"all", "deny"},
                {"extra", "deny"},
                {"address", "allow"},
                {"return-type", "deny"},
            };
            const auto flags = argo::manifest::lints_to_cxx_flags(lc);
            ctx.expect(flags == std::vector<std::string>{"-Wall", "-Wextra", "-Werror",
                                                         "-Werror=return-type", "-Wno-address"},
                       "group deny emits -Wall -Wextra -Werror before specific flags & -Wno-*");
        }

        // clippy_preset_checks
        {
            const auto rec = argo::manifest::clippy_preset_checks("recommended");
            const auto strict = argo::manifest::clippy_preset_checks("strict");
            ctx.expect(rec.starts_with("-*,"), "recommended preset starts with -*,");
            ctx.expect(rec.contains("bugprone-use-after-move") &&
                           rec.contains("bugprone-dangling-handle") &&
                           rec.contains("bugprone-unchecked-optional-access") &&
                           rec.contains("bugprone-infinite-loop") &&
                           rec.contains("bugprone-suspicious-stringview-data-usage") &&
                           rec.contains("performance-unnecessary-copy-initialization") &&
                           rec.contains("performance-unnecessary-value-param") &&
                           rec.contains("performance-move-const-arg") &&
                           rec.contains("performance-no-automatic-move") &&
                           rec.contains("performance-trivially-destructible") &&
                           rec.contains("concurrency-mt-unsafe") &&
                           rec.contains("modernize-use-nodiscard") &&
                           rec.contains("modernize-use-override") &&
                           rec.contains("misc-const-correctness"),
                       "recommended preset contains all curated C++23 checks");
            ctx.expect(strict.starts_with("-*,") && strict.size() > rec.size(),
                       "strict preset is strictly larger than recommended");
            ctx.expect(strict.contains("bugprone-use-after-move") &&
                           strict.contains("cppcoreguidelines-narrowing-conversions"),
                       "strict preset includes recommended and extra strict checks");
            ctx.expect(argo::manifest::clippy_preset_checks("").empty(),
                       "empty preset returns empty string");
            ctx.expect(argo::manifest::clippy_preset_checks("unknown").empty(),
                       "unknown preset returns empty string");
        }

        // [workspace.lints.*] + [lints] workspace = true inheritance (pure & with overrides)
        {
            constexpr std::string_view kWsLints =
                "[workspace]\n"
                "members = [\"crates/*\"]\n"
                "\n"
                "[workspace.lints.cxx]\n"
                "all = \"warn\"\n"
                "shadow = \"deny\"\n"
                "conversion = \"deny\"\n"
                "\n"
                "[workspace.lints.clippy]\n"
                "preset = \"strict\"\n"
                "checks = [\"modernize-use-nullptr\"]\n";

            const auto ws_res = argo::manifest::parse_manifest(kWsLints);
            ctx.expect(ws_res.has_value(), "[workspace.lints.*] parses cleanly");
            if (ws_res && ws_res->workspace) {
                ctx.expect(ws_res->warnings.empty(),
                           "[workspace.lints.*] emits zero unknown-key warnings");
                ctx.expect(ws_res->workspace->lints.has_value(), "workspace.lints populated");
                if (ws_res->workspace->lints) {
                    ctx.expect_eq(ws_res->workspace->lints->clippy_preset, std::string("strict"),
                                  "workspace clippy preset == strict");
                    ctx.expect_eq(ws_res->workspace->lints->cxx.size(), std::size_t{3},
                                  "workspace has 3 cxx lints");
                }

                auto mem = argo::manifest::parse_manifest(
                    "[package]\n"
                    "name = \"child\"\n"
                    "version = \"0.1.0\"\n"
                    "\n"
                    "[lints]\n"
                    "workspace = true\n"
                    "\n"
                    "[lints.cxx]\n"
                    "shadow = \"allow\"\n"
                    "dangling = \"deny\"\n"
                    "\n"
                    "[lints.clippy]\n"
                    "checks = [\"readability-braces-around-statements\"]\n");
                ctx.expect(mem.has_value(), "[lints] workspace = true with overrides parses");
                if (mem) {
                    ctx.expect(mem->warnings.empty(),
                               "[lints] workspace = true emits zero warnings");
                    ctx.expect(mem->lints.workspace, "member lints.workspace == true before resolve");
                    const auto inh = argo::manifest::resolve_workspace_inheritance(
                        *mem, *ws_res->workspace, "/ws");
                    ctx.expect(inh.has_value(), "resolve_workspace_inheritance resolves lints");
                    ctx.expect(!mem->lints.workspace,
                               "member lints.workspace cleared after resolution");
                    ctx.expect_eq(mem->lints.cxx.at("all"), std::string("warn"),
                                  "inherited cxx.all");
                    ctx.expect_eq(mem->lints.cxx.at("conversion"), std::string("deny"),
                                  "inherited cxx.conversion");
                    ctx.expect_eq(mem->lints.cxx.at("shadow"), std::string("allow"),
                                  "member override cxx.shadow == allow wins");
                    ctx.expect_eq(mem->lints.cxx.at("dangling"), std::string("deny"),
                                  "member addition cxx.dangling == deny preserved");
                    ctx.expect_eq(mem->lints.clippy_preset, std::string("strict"),
                                  "inherited clippy preset");
                    ctx.expect(mem->lints.clippy_checks ==
                                   std::vector<std::string>{"modernize-use-nullptr",
                                                            "readability-braces-around-statements"},
                               "merged clippy checks");
                }

                // Workspace without [workspace.lints] fails inheritance
                argo::manifest::WorkspaceConfig empty_ws;
                auto no_ws_lints = argo::manifest::parse_manifest(
                    "[package]\nname = \"x\"\nversion = \"0.1.0\"\n[lints]\nworkspace = true\n");
                ctx.expect(no_ws_lints.has_value(), "member with lints.workspace = true parses");
                if (no_ws_lints) {
                    const auto err = argo::manifest::resolve_workspace_inheritance(
                        *no_ws_lints, empty_ws, "/ws");
                    ctx.expect(!err.has_value(),
                               "missing [workspace.lints] fails resolve_workspace_inheritance");
                }
            }
        }

        // Strict validation errors on [lints*] / [workspace.lints*]
        ctx.expect(!argo::manifest::parse_manifest(
                        "[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                        "[lints.cxx]\nshadow = \"forbid\"\n")
                        .has_value(),
                   "unknown lint level 'forbid' rejected");
        ctx.expect(!argo::manifest::parse_manifest(
                        "[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                        "[lints.cxx]\nshadow = 1\n")
                        .has_value(),
                   "non-string lint level rejected");
        ctx.expect(!argo::manifest::parse_manifest(
                        "[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                        "[lints.cxx]\n\"-Wall\" = \"warn\"\n")
                        .has_value(),
                   "lint key starting with '-' rejected");
        ctx.expect(!argo::manifest::parse_manifest(
                        "[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                        "[lints.cxx]\n\"bad key\" = \"warn\"\n")
                        .has_value(),
                   "lint key with space rejected");
        ctx.expect(!argo::manifest::parse_manifest(
                        "[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                        "[lints.cxx]\n\"foo=bar\" = \"deny\"\n")
                        .has_value(),
                   "lint key with '=' rejected");
        ctx.expect(!argo::manifest::parse_manifest(
                        "[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                        "[lints.clippy]\npreset = \"ultra\"\n")
                        .has_value(),
                   "unknown clippy preset rejected");
        ctx.expect(!argo::manifest::parse_manifest(
                        "[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                        "[lints.clippy]\npreset = \"\"\n")
                        .has_value(),
                   "empty clippy preset string rejected");
        ctx.expect(!argo::manifest::parse_manifest(
                        "[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                        "[lints.clippy]\nchecks = \"modernize-*\"\n")
                        .has_value(),
                   "non-array clippy checks rejected");
        ctx.expect(!argo::manifest::parse_manifest(
                        "[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                        "[lints.clippy]\nchecks = [\"\"]\n")
                        .has_value(),
                   "empty check entry in clippy checks rejected");
        ctx.expect(!argo::manifest::parse_manifest(
                        "[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                        "[lints]\nworkspace = \"yes\"\n")
                        .has_value(),
                   "non-bool lints.workspace rejected");
        ctx.expect(!argo::manifest::parse_manifest(
                        "[workspace]\nmembers = []\n"
                        "[workspace.lints]\nworkspace = true\n")
                        .has_value(),
                   "[workspace.lints] cannot specify workspace = true");
        ctx.expect(!argo::manifest::parse_manifest(
                        "[workspace]\nmembers = []\n"
                        "[workspace.lints.cxx]\nconversion = \"error\"\n")
                        .has_value(),
                   "invalid level in [workspace.lints.cxx] rejected");
        ctx.expect(!argo::manifest::parse_manifest(
                        "lints = \"bad\"\n"
                        "[package]\nname = \"a\"\nversion = \"0.1.0\"\n")
                        .has_value(),
                   "non-table top-level lints rejected");
    }

    // 12. Multi-Edition C++ support ("11", "14", "17", "20", "23", "26") & helper predicates
    {
        static_assert(argo::manifest::is_supported_edition("11"));
        static_assert(argo::manifest::is_supported_edition("14"));
        static_assert(argo::manifest::is_supported_edition("17"));
        static_assert(argo::manifest::is_supported_edition("20"));
        static_assert(argo::manifest::is_supported_edition("23"));
        static_assert(argo::manifest::is_supported_edition("26"));
        static_assert(!argo::manifest::is_supported_edition(""));
        static_assert(!argo::manifest::is_supported_edition("98"));
        static_assert(!argo::manifest::is_supported_edition("25"));
        static_assert(!argo::manifest::is_supported_edition("c++23"));

        static_assert(argo::manifest::edition_year_short("11") == 11);
        static_assert(argo::manifest::edition_year_short("14") == 14);
        static_assert(argo::manifest::edition_year_short("17") == 17);
        static_assert(argo::manifest::edition_year_short("20") == 20);
        static_assert(argo::manifest::edition_year_short("23") == 23);
        static_assert(argo::manifest::edition_year_short("26") == 26);
        static_assert(argo::manifest::edition_year_short("") == 23);
        static_assert(argo::manifest::edition_year_short("98") == 23);

        static_assert(!argo::manifest::edition_supports_modules("11"));
        static_assert(!argo::manifest::edition_supports_modules("14"));
        static_assert(!argo::manifest::edition_supports_modules("17"));
        static_assert(argo::manifest::edition_supports_modules("20"));
        static_assert(argo::manifest::edition_supports_modules("23"));
        static_assert(argo::manifest::edition_supports_modules("26"));
        static_assert(argo::manifest::edition_supports_modules(""));

        static_assert(!argo::manifest::edition_supports_import_std("11"));
        static_assert(!argo::manifest::edition_supports_import_std("14"));
        static_assert(!argo::manifest::edition_supports_import_std("17"));
        static_assert(!argo::manifest::edition_supports_import_std("20"));
        static_assert(argo::manifest::edition_supports_import_std("23"));
        static_assert(argo::manifest::edition_supports_import_std("26"));
        static_assert(argo::manifest::edition_supports_import_std(""));

        constexpr std::array<std::string_view, 6> kEditions = {"11", "14", "17", "20", "23", "26"};
        for (const std::string_view ed : kEditions) {
            ctx.expect(argo::manifest::is_supported_edition(ed),
                       std::format("edition '{}' is supported", ed));
            ctx.expect_eq(argo::manifest::edition_to_cxx_standard(ed), "c++" + std::string(ed),
                          std::format("edition_to_cxx_standard({})", ed));
            ctx.expect_eq(argo::manifest::edition_to_std_flag(ed), "-std=c++" + std::string(ed),
                          std::format("edition_to_std_flag({})", ed));

            const auto toml = std::format("[package]\nname = \"ed{}\"\nversion = \"0.1.0\"\n"
                                          "edition = \"{}\"\n",
                                          ed, ed);
            const auto parsed = argo::manifest::parse_manifest(toml);
            ctx.expect(parsed.has_value(), std::format("manifest with edition '{}' parses", ed));
            if (parsed) {
                ctx.expect_eq(parsed->package.edition, std::string(ed),
                              std::format("parsed package.edition == '{}'", ed));
            }
        }
        ctx.expect_eq(argo::manifest::edition_to_cxx_standard(""), std::string("c++23"),
                      "empty edition defaults to c++23");
        ctx.expect_eq(argo::manifest::edition_to_std_flag(""), std::string("-std=c++23"),
                      "empty edition std flag defaults to -std=c++23");

        // Error message on unsupported edition lists all supported editions
        for (const std::string_view bad_ed : {"98", "25", "03", "c++20"}) {
            const auto bad = argo::manifest::parse_manifest(
                std::format("[package]\nname = \"a\"\nversion = \"0.1.0\"\nedition = \"{}\"\n",
                            bad_ed));
            ctx.expect(!bad.has_value(), std::format("edition '{}' is rejected", bad_ed));
            if (!bad) {
                ctx.expect(bad.error().contains("\"11\"") && bad.error().contains("\"14\"") &&
                               bad.error().contains("\"17\"") && bad.error().contains("\"20\"") &&
                               bad.error().contains("\"23\"") && bad.error().contains("\"26\""),
                           "unsupported edition error lists all supported editions");
            }
        }

        // Workspace inheritance of non-23 editions
        for (const std::string_view ws_ed : {"11", "17", "20", "26"}) {
            const auto ws_toml = std::format("[workspace]\nmembers = [\"m\"]\n"
                                             "[workspace.package]\n"
                                             "version = \"0.3.0\"\n"
                                             "edition = \"{}\"\n",
                                             ws_ed);
            const auto ws_res = argo::manifest::parse_manifest(ws_toml);
            ctx.expect(ws_res.has_value() && ws_res->workspace.has_value(),
                       std::format("workspace.package.edition = '{}' parses", ws_ed));
            if (ws_res && ws_res->workspace) {
                ctx.expect(ws_res->workspace->package_defaults.edition ==
                               std::optional<std::string>{std::string(ws_ed)},
                           std::format("workspace package default edition == '{}'", ws_ed));
                auto mem = argo::manifest::parse_manifest(
                    "[package]\nname = \"m\"\nversion = { workspace = true }\n"
                    "edition = { workspace = true }\n");
                ctx.expect(mem.has_value(), "member inheriting non-23 edition parses");
                if (mem) {
                    const auto inh = argo::manifest::resolve_workspace_inheritance(
                        *mem, *ws_res->workspace, "/ws");
                    ctx.expect(inh.has_value(), "resolve_workspace_inheritance succeeds");
                    ctx.expect_eq(mem->package.edition, std::string(ws_ed),
                                  std::format("member inherited edition '{}'", ws_ed));
                }
            }
        }
        ctx.expect(!argo::manifest::parse_manifest("[workspace]\nmembers = []\n"
                                                   "[workspace.package]\nedition = \"98\"\n")
                        .has_value(),
                   "workspace.package.edition = 98 is rejected");
    }

    // 13. Foundation Pack: [build].exclude & system_include_dirs, per-target [lib]/[[bin]]/[[test]]
    //     fields, bare Dependency exclude/system_include_dirs, and zero unknown-key warnings
    {
        constexpr std::string_view kFoundation =
            "[package]\n"
            "name = \"foundation-demo\"\n"
            "version = \"0.1.0\"\n"
            "edition = \"17\"\n"
            "\n"
            "[build]\n"
            "sources = [\"src/**/*.cpp\"]\n"
            "exclude = [\"src/win_only.cpp\", \"src/cuda/**/*.cpp\"]\n"
            "include_dirs = [\"include\"]\n"
            "system_include_dirs = [\"third_party\", \"vendor/eigen\"]\n"
            "private_defines = [\"_POSIX_SOURCE\", \"INTERNAL_ONLY=1\"]\n"
            "public_defines = [\"EXPORTED_API=1\"]\n"
            "\n"
            "[lib]\n"
            "name = \"foundation_core\"\n"
            "crate-type = [\"staticlib\", \"cdylib\"]\n"
            "sources = [\"src/c_api.cpp\"]\n"
            "exclude = [\"src/cli_only.cpp\"]\n"
            "include_dirs = [\"src/internal\"]\n"
            "system_include_dirs = [\"third_party/lib_only\"]\n"
            "defines = [\"BUILDING_LIB=1\"]\n"
            "flags = [\"-fvisibility=hidden\"]\n"
            "link_flags = [\"-Wl,--version-script=exports.map\"]\n"
            "\n"
            "[[bin]]\n"
            "name = \"cli-tool\"\n"
            "path = \"src/cli/main.cpp\"\n"
            "sources = [\"src/cli/args.cpp\"]\n"
            "exclude = [\"src/cli/legacy.cpp\"]\n"
            "include_dirs = [\"src/cli\"]\n"
            "system_include_dirs = [\"third_party/cli\"]\n"
            "defines = [\"CLI_MODE=1\"]\n"
            "flags = [\"-Wno-unused-parameter\"]\n"
            "link_flags = [\"-pthread\"]\n"
            "\n"
            "[[bin]]\n"
            "name = \"sources-only-bin\"\n"
            "sources = [\"tools/entry.cpp\", \"tools/helper.cpp\"]\n"
            "\n"
            "[[test]]\n"
            "name = \"unit_suite\"\n"
            "path = \"test/setup.cpp\"\n"
            "sources = [\"test/**/*.cpp\"]\n"
            "exclude = [\"test/slow_*.cpp\"]\n"
            "include_dirs = [\"test\"]\n"
            "system_include_dirs = [\"third_party/catch2\"]\n"
            "defines = [\"TEST_SUITE=1\"]\n"
            "flags = [\"-Wno-shadow\"]\n"
            "link_flags = [\"-pthread\"]\n"
            "harness = false\n"
            "\n"
            "[[test]]\n"
            "name = \"sources_only_test\"\n"
            "sources = [\"test/a.cpp\", \"test/b.cpp\"]\n"
            "\n"
            "[dependencies]\n"
            "bare-dep = { path = \"../bare\", include_dirs = [\"inc\"], "
            "system_include_dirs = [\"third_party\"], sources = [\"src/*.cpp\"], "
            "exclude = [\"src/test_*.cpp\"] }\n";

        const auto res = argo::manifest::parse_manifest(kFoundation);
        ctx.expect(res.has_value(), "foundation pack manifest parses cleanly");
        if (res) {
            ctx.expect(res->warnings.empty(),
                       "foundation pack manifest emits zero unknown-key warnings");

            // [build]
            ctx.expect(res->build.exclude ==
                           std::vector<std::string>{"src/win_only.cpp", "src/cuda/**/*.cpp"},
                       "build.exclude parsed");
            ctx.expect(res->build.system_include_dirs ==
                           std::vector<std::string>{"third_party", "vendor/eigen"},
                       "build.system_include_dirs parsed");
            ctx.expect(res->build.private_defines ==
                           std::vector<std::string>{"_POSIX_SOURCE", "INTERNAL_ONLY=1"},
                       "build.private_defines parsed");
            ctx.expect(res->build.public_defines == std::vector<std::string>{"EXPORTED_API=1"},
                       "build.public_defines parsed");

            // [lib]
            ctx.expect(res->lib.sources == std::vector<std::string>{"src/c_api.cpp"},
                       "lib.sources parsed");
            ctx.expect(res->lib.exclude == std::vector<std::string>{"src/cli_only.cpp"},
                       "lib.exclude parsed");
            ctx.expect(res->lib.include_dirs == std::vector<std::string>{"src/internal"},
                       "lib.include_dirs parsed");
            ctx.expect(res->lib.system_include_dirs ==
                           std::vector<std::string>{"third_party/lib_only"},
                       "lib.system_include_dirs parsed");
            ctx.expect(res->lib.defines == std::vector<std::string>{"BUILDING_LIB=1"},
                       "lib.defines parsed");
            ctx.expect(res->lib.flags == std::vector<std::string>{"-fvisibility=hidden"},
                       "lib.flags parsed");
            ctx.expect(res->lib.link_flags ==
                           std::vector<std::string>{"-Wl,--version-script=exports.map"},
                       "lib.link_flags parsed");

            // [[bin]]
            ctx.expect_eq(res->bins.size(), std::size_t{2}, "2 [[bin]] targets parsed");
            if (res->bins.size() == 2) {
                const auto& b0 = res->bins[0];
                ctx.expect_eq(b0.name, std::string("cli-tool"), "bin[0].name");
                ctx.expect_eq(b0.path.string(), std::string("src/cli/main.cpp"), "bin[0].path");
                ctx.expect(b0.sources == std::vector<std::string>{"src/cli/args.cpp"},
                           "bin[0].sources");
                ctx.expect(b0.exclude == std::vector<std::string>{"src/cli/legacy.cpp"},
                           "bin[0].exclude");
                ctx.expect(b0.include_dirs == std::vector<std::string>{"src/cli"},
                           "bin[0].include_dirs");
                ctx.expect(b0.system_include_dirs == std::vector<std::string>{"third_party/cli"},
                           "bin[0].system_include_dirs");
                ctx.expect(b0.defines == std::vector<std::string>{"CLI_MODE=1"}, "bin[0].defines");
                ctx.expect(b0.flags == std::vector<std::string>{"-Wno-unused-parameter"},
                           "bin[0].flags");
                ctx.expect(b0.link_flags == std::vector<std::string>{"-pthread"},
                           "bin[0].link_flags");
                ctx.expect(b0.harness, "bin[0].harness defaults to true");

                const auto& b1 = res->bins[1];
                ctx.expect_eq(b1.name, std::string("sources-only-bin"), "bin[1].name");
                ctx.expect(b1.path.empty(), "bin[1].path omitted");
                ctx.expect(b1.sources ==
                               std::vector<std::string>{"tools/entry.cpp", "tools/helper.cpp"},
                           "bin[1].sources parsed");
            }

            // [[test]]
            ctx.expect_eq(res->tests.size(), std::size_t{2}, "2 [[test]] targets parsed");
            if (res->tests.size() == 2) {
                const auto& t0 = res->tests[0];
                ctx.expect_eq(t0.name, std::string("unit_suite"), "test[0].name");
                ctx.expect_eq(t0.path.string(), std::string("test/setup.cpp"), "test[0].path");
                ctx.expect(t0.sources == std::vector<std::string>{"test/**/*.cpp"},
                           "test[0].sources");
                ctx.expect(t0.exclude == std::vector<std::string>{"test/slow_*.cpp"},
                           "test[0].exclude");
                ctx.expect(t0.include_dirs == std::vector<std::string>{"test"},
                           "test[0].include_dirs");
                ctx.expect(t0.system_include_dirs ==
                               std::vector<std::string>{"third_party/catch2"},
                           "test[0].system_include_dirs");
                ctx.expect(t0.defines == std::vector<std::string>{"TEST_SUITE=1"},
                           "test[0].defines");
                ctx.expect(t0.flags == std::vector<std::string>{"-Wno-shadow"}, "test[0].flags");
                ctx.expect(t0.link_flags == std::vector<std::string>{"-pthread"},
                           "test[0].link_flags");
                ctx.expect(!t0.harness, "test[0].harness == false");

                const auto& t1 = res->tests[1];
                ctx.expect_eq(t1.name, std::string("sources_only_test"), "test[1].name");
                ctx.expect(t1.path.empty(), "test[1].path omitted");
                ctx.expect(t1.sources == std::vector<std::string>{"test/a.cpp", "test/b.cpp"},
                           "test[1].sources parsed");
                ctx.expect(t1.harness, "test[1].harness defaults to true");
            }

            // Bare dependency exclude & system_include_dirs + synthesize_bare_manifest
            ctx.expect_eq(res->dependencies.size(), std::size_t{1}, "1 bare dep");
            if (res->dependencies.size() == 1) {
                const auto& dep = res->dependencies[0];
                ctx.expect(dep.has_bare_config, "bare dep sets has_bare_config");
                ctx.expect(dep.system_include_dirs == std::vector<std::string>{"third_party"},
                           "dep.system_include_dirs parsed");
                ctx.expect(dep.exclude == std::vector<std::string>{"src/test_*.cpp"},
                           "dep.exclude parsed");

                const auto synth = argo::manifest::synthesize_bare_manifest(dep, {});
                ctx.expect(synth.build.system_include_dirs ==
                               std::vector<std::string>{"third_party"},
                           "synthesize_bare_manifest propagates system_include_dirs");
                ctx.expect(synth.build.exclude == std::vector<std::string>{"src/test_*.cpp"},
                           "synthesize_bare_manifest propagates exclude");
            }
        }

        // TargetSpec aggregate initialization `{name, path}` still compiles
        {
            const argo::manifest::TargetSpec agg{"legacy", std::filesystem::path("src/a.cpp")};
            ctx.expect_eq(agg.name, std::string("legacy"), "aggregate TargetSpec name");
            ctx.expect_eq(agg.path.string(), std::string("src/a.cpp"), "aggregate TargetSpec path");
            ctx.expect(agg.harness && agg.sources.empty(), "aggregate TargetSpec defaults");
        }

        // Negative validation cases for foundation pack fields
        ctx.expect(!argo::manifest::parse_manifest("[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                                                   "[build]\nexclude = \"src/bad.cpp\"\n")
                        .has_value(),
                   "non-array build.exclude rejected");
        ctx.expect(!argo::manifest::parse_manifest(
                        "[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                        "[build]\nsystem_include_dirs = \"third_party\"\n")
                        .has_value(),
                   "non-array build.system_include_dirs rejected");
        ctx.expect(!argo::manifest::parse_manifest("[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                                                   "[build]\nprivate_defines = \"FOO=1\"\n")
                        .has_value(),
                   "non-array build.private_defines rejected");
        ctx.expect(!argo::manifest::parse_manifest("[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                                                   "[build]\npublic_defines = 42\n")
                        .has_value(),
                   "non-array build.public_defines rejected");
        ctx.expect(!argo::manifest::parse_manifest("[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                                                   "[lib]\nlink_flags = \"-Wl,-z\"\n")
                        .has_value(),
                   "non-array lib.link_flags rejected");
        ctx.expect(!argo::manifest::parse_manifest("[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                                                   "[[bin]]\nname = \"empty_bin\"\n")
                        .has_value(),
                   "[[bin]] without path or sources rejected");
        ctx.expect(!argo::manifest::parse_manifest("[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                                                   "[[test]]\nname = \"empty_test\"\n")
                        .has_value(),
                   "[[test]] without path or sources rejected");
        ctx.expect(!argo::manifest::parse_manifest(
                        "[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                        "[[test]]\nname = \"dup\"\npath = \"test/a.cpp\"\n"
                        "[[test]]\nname = \"dup\"\npath = \"test/b.cpp\"\n")
                        .has_value(),
                   "duplicate [[test]] target name rejected");
        ctx.expect(!argo::manifest::parse_manifest(
                        "[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                        "[[test]]\nname = \"t\"\npath = \"test/a.cpp\"\nharness = \"yes\"\n")
                        .has_value(),
                   "non-bool [[test]].harness rejected");
    }

    return ctx.summary();
}
