import std;
import argo.test;
import argo.cmd.scaffold;
import argo.manifest;

int main() {
    argo::test::Context ctx;

    // 1. Valid Argo.toml
    {
        constexpr std::string_view kValid = "[package]\n"
                                            "name = \"hello\"\n"
                                            "version = \"0.2.0\"\n"
                                            "edition = \"23\"\n";
        const auto res = argo::manifest::parse_manifest(kValid);
        ctx.expect(res.has_value(), "valid manifest parses");
        if (res) {
            ctx.expect(res->has_package, "has_package == true");
            ctx.expect(!res->workspace.has_value(), "no workspace by default");
            ctx.expect_eq(res->package.name, std::string("hello"), "package.name");
            ctx.expect_eq(res->package.version, std::string("0.2.0"), "package.version");
            ctx.expect_eq(res->package.edition, std::string("23"), "package.edition");
            ctx.expect_eq(res->dev_profile.opt_level, 0, "default dev opt_level == 0");
            ctx.expect(res->dev_profile.debug, "default dev debug == true");
            ctx.expect_eq(res->release_profile.opt_level, 3, "default release opt_level == 3");
            ctx.expect(!res->release_profile.debug, "default release debug == false");
            ctx.expect_eq(res->build.scanner, std::string("auto"), "default scanner == auto");
        }
    }

    // 1b. Custom [profile.dev] and [profile.release] overrides
    {
        constexpr std::string_view kProfiles = "[package]\n"
                                               "name = \"tuned\"\n"
                                               "version = \"0.1.0\"\n"
                                               "\n"
                                               "[profile.dev]\n"
                                               "opt_level = 1\n"
                                               "debug = true\n"
                                               "\n"
                                               "[profile.release]\n"
                                               "opt_level = 2\n"
                                               "debug = true\n";
        const auto res = argo::manifest::parse_manifest(kProfiles);
        ctx.expect(res.has_value(), "manifest with custom profiles parses");
        if (res) {
            ctx.expect_eq(res->dev_profile.opt_level, 1, "custom dev opt_level == 1");
            ctx.expect(res->dev_profile.debug, "custom dev debug == true");
            ctx.expect_eq(res->release_profile.opt_level, 2, "custom release opt_level == 2");
            ctx.expect(res->release_profile.debug, "custom release debug == true");
        }

        // Invalid profile values
        ctx.expect(
            !argo::manifest::parse_manifest(
                 "[package]\nname = \"a\"\nversion = \"0.1.0\"\n[profile.dev]\nopt_level = 4\n")
                 .has_value(),
            "opt_level > 3 is rejected");
        ctx.expect(
            !argo::manifest::parse_manifest(
                 "[package]\nname = \"a\"\nversion = \"0.1.0\"\n[profile.dev]\nopt_level = -1\n")
                 .has_value(),
            "opt_level < 0 is rejected");
        ctx.expect(
            !argo::manifest::parse_manifest("[package]\nname = \"a\"\nversion = "
                                            "\"0.1.0\"\n[profile.release]\ndebug = \"yes\"\n")
                 .has_value(),
            "non-bool profile.debug is rejected");
    }

    // 1c. [dependencies] with local path inline tables & registry shorthand
    {
        constexpr std::string_view kWithDeps = "[package]\n"
                                               "name = \"app\"\n"
                                               "version = \"0.1.0\"\n"
                                               "\n"
                                               "[dependencies]\n"
                                               "math_lib = { path = \"../math_lib\" }\n"
                                               "util = { path = \"./vendor/util\" }\n";
        const auto res = argo::manifest::parse_manifest(kWithDeps);
        ctx.expect(res.has_value(), "manifest with [dependencies] parses");
        if (res) {
            ctx.expect_eq(res->dependencies.size(), std::size_t{2}, "parsed 2 dependencies");
            if (res->dependencies.size() == 2) {
                ctx.expect_eq(res->dependencies[0].name, std::string("math_lib"), "dep[0].name");
                ctx.expect_eq(res->dependencies[0].path.string(), std::string("../math_lib"),
                              "dep[0].path");
                ctx.expect(res->dependencies[0].kind == argo::manifest::DependencyKind::Path,
                           "dep[0].kind == Path");
                ctx.expect_eq(res->dependencies[1].name, std::string("util"), "dep[1].name");
                ctx.expect_eq(res->dependencies[1].path.string(), std::string("./vendor/util"),
                              "dep[1].path");
            }
        }

        // Registry shorthand parses cleanly as DependencyKind::Registry
        const auto reg_short = argo::manifest::parse_manifest(
            "[package]\nname = \"a\"\nversion = \"0.1.0\"\n[dependencies]\nfoo = \"^1.2\"\n");
        ctx.expect(reg_short.has_value(), "registry shorthand string dependency parses");
        if (reg_short && reg_short->dependencies.size() == 1) {
            ctx.expect(reg_short->dependencies[0].kind == argo::manifest::DependencyKind::Registry,
                       "shorthand is Registry kind");
            ctx.expect_eq(reg_short->dependencies[0].version_req, std::string("^1.2"),
                          "shorthand version_req");
        }

        // Invalid dependency declarations
        ctx.expect(!argo::manifest::parse_manifest("[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                                                   "[dependencies]\nfoo = 123\n")
                        .has_value(),
                   "non-string/non-table dependency is rejected");
        ctx.expect(!argo::manifest::parse_manifest("[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                                                   "[dependencies]\nfoo = \"\"\n")
                        .has_value(),
                   "empty string dependency is rejected");
        ctx.expect(!argo::manifest::parse_manifest("[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                                                   "[dependencies]\nfoo = {}\n")
                        .has_value(),
                   "dependency missing source field is rejected");
        ctx.expect(!argo::manifest::parse_manifest("[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                                                   "[dependencies]\nfoo = { path = \"\" }\n")
                        .has_value(),
                   "dependency with empty path is rejected");
    }

    // 2. Omitted edition defaults to "23"
    {
        constexpr std::string_view kDefaultEdition = "[package]\n"
                                                     "name = \"hello\"\n"
                                                     "version = \"0.1.0\"\n";
        const auto res = argo::manifest::parse_manifest(kDefaultEdition);
        ctx.expect(res.has_value(), "manifest without edition succeeds");
        if (res) {
            ctx.expect_eq(res->package.edition, std::string("23"), "default edition is 23");
        }
    }

    // 3. Invalid manifests
    {
        ctx.expect(!argo::manifest::parse_manifest("name = \"hello\"\n").has_value(),
                   "missing [package] and [workspace] is rejected");
        ctx.expect(!argo::manifest::parse_manifest("[package]\nversion = \"0.1.0\"\n").has_value(),
                   "missing package.name is rejected");
        ctx.expect(!argo::manifest::parse_manifest("[package]\nname = \"\"\nversion = \"0.1.0\"\n")
                        .has_value(),
                   "empty package.name is rejected");
        ctx.expect(!argo::manifest::parse_manifest("[package]\nname = \"a\"\n").has_value(),
                   "missing package.version is rejected");
        ctx.expect(!argo::manifest::parse_manifest(
                        "[package]\nname = \"a\"\nversion = \"0.1.0\"\nedition = \"98\"\n")
                        .has_value(),
                   "unsupported edition string 98 is rejected");
        ctx.expect(!argo::manifest::parse_manifest(
                        "[package]\nname = \"a\"\nversion = \"0.1.0\"\nedition = \"25\"\n")
                        .has_value(),
                   "unsupported edition string 25 is rejected");
        ctx.expect(!argo::manifest::parse_manifest(
                        "[package]\nname = \"a\"\nversion = \"0.1.0\"\nedition = 23\n")
                        .has_value(),
                   "non-string edition is rejected");
    }

    // 4. Integration with `new_project` + `load_manifest`
    {
        auto tmp = argo::test::TempDir::create("manifest");
        ctx.expect(tmp.has_value(), "TempDir created for manifest_test");
        if (tmp) {
            const auto proj = tmp->path() / "demo_app";
            const auto created = argo::cmd::new_project(proj, argo::cmd::ProjectKind::Bin);
            ctx.expect(created.has_value(), "new_project creates Argo.toml");

            const auto loaded = argo::manifest::load_manifest(proj);
            ctx.expect(loaded.has_value(), "load_manifest reads scaffolded Argo.toml");
            if (loaded) {
                ctx.expect_eq(loaded->package.name, std::string("demo_app"), "loaded name");
                ctx.expect_eq(loaded->package.version, std::string("0.1.0"), "loaded version");
                ctx.expect_eq(loaded->package.edition, std::string("23"), "loaded edition");
            }

            const auto missing = argo::manifest::load_manifest(tmp->path() / "no_such_proj");
            ctx.expect(!missing.has_value(), "load_manifest fails when Argo.toml is missing");
        }
    }

    // 5. `[build]` (`pkg_config`, `scanner`, etc.) and `[profile.*].flags`
    {
        const auto res =
            argo::manifest::parse_manifest("[package]\n"
                                           "name = \"app\"\n"
                                           "version = \"0.1.0\"\n"
                                           "description = \"Cargo-like C++23 tool\"\n"
                                           "license = \"MIT\"\n"
                                           "build = \"scripts/gen.cpp\"\n"
                                           "[build]\n"
                                           "flags = [\"-Wall\", \"-Wextra\"]\n"
                                           "include_dirs = [\"include\"]\n"
                                           "defines = [\"APP_VERSION=1\"]\n"
                                           "links = [\"m\", \"sqlite3\"]\n"
                                           "pkg_config = [\"zlib\", \"openssl\"]\n"
                                           "scanner = \"clang-scan-deps\"\n"
                                           "[profile.dev]\n"
                                           "flags = [\"-fsanitize=address,undefined\"]\n");
        ctx.expect(res.has_value(), "manifest with extended [package] and [build] parses");
        if (res) {
            ctx.expect_eq(res->package.description, std::string("Cargo-like C++23 tool"),
                          "package.description");
            ctx.expect_eq(res->package.license, std::string("MIT"), "package.license");
            ctx.expect(res->package.build_script == std::optional<std::string>("scripts/gen.cpp"),
                       "package.build custom script");
            ctx.expect(!res->package.build_disabled, "build not disabled");
            ctx.expect_eq(res->build.flags.size(), std::size_t{2}, "2 build.flags");
            ctx.expect_eq(res->build.include_dirs.size(), std::size_t{1}, "1 build.include_dirs");
            ctx.expect_eq(res->build.defines.size(), std::size_t{1}, "1 build.defines");
            ctx.expect_eq(res->build.links.size(), std::size_t{2}, "2 build.links");
            ctx.expect_eq(res->build.pkg_config.size(), std::size_t{2}, "2 build.pkg_config");
            ctx.expect_eq(res->build.scanner, std::string("clang-scan-deps"), "build.scanner");
            ctx.expect_eq(res->dev_profile.flags.size(), std::size_t{1}, "1 dev_profile.flags");
        }

        // build = false disables build script
        const auto no_build = argo::manifest::parse_manifest(
            "[package]\nname = \"a\"\nversion = \"0.1.0\"\nbuild = false\n");
        ctx.expect(no_build.has_value() && no_build->package.build_disabled &&
                       !no_build->package.build_script.has_value(),
                   "package.build = false sets build_disabled");

        // Invalid build fields
        ctx.expect(!argo::manifest::parse_manifest(
                        "[package]\nname = \"a\"\nversion = \"0.1.0\"\nbuild = \"\"\n")
                        .has_value(),
                   "empty package.build string rejected");
        ctx.expect(!argo::manifest::parse_manifest(
                        "[package]\nname = \"a\"\nversion = \"0.1.0\"\n[build]\nflags = \"-W\"\n")
                        .has_value(),
                   "non-array build.flags rejected");
        ctx.expect(!argo::manifest::parse_manifest("[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                                                   "[build]\nscanner = \"unknown\"\n")
                        .has_value(),
                   "invalid build.scanner rejected");
    }

    // 6. All 5 dependency forms across [dependencies], [dev-dependencies], [build-dependencies],
    //    explicit targets ([[bin]], [[example]], [[bench]]), and [registries.<name>]
    {
        constexpr std::string_view kFull =
            "[package]\n"
            "name = \"my-app\"\n"
            "version = \"0.1.0\"\n"
            "\n"
            "[[bin]]\n"
            "name = \"custom-cli\"\n"
            "path = \"src/cli_entry.cpp\"\n"
            "\n"
            "[[example]]\n"
            "name = \"demo\"\n"
            "path = \"examples/demo.cpp\"\n"
            "\n"
            "[[bench]]\n"
            "name = \"parse_bench\"\n"
            "path = \"benches/parse_bench.cpp\"\n"
            "\n"
            "[dependencies]\n"
            "json-mod = \"^1.2\"\n"
            "math-mod = { version = \"~2.0.1\", registry = \"my-reg\", package = \"real-math\" }\n"
            "net-mod = { git = \"https://example.com/net.git\", tag = \"v0.4.0\" }\n"
            "local-util = { path = \"../local-util\" }\n"
            "argo-toml = { workspace = true }\n"
            "\n"
            "[dev-dependencies]\n"
            "test-kit = { git = \"https://example.com/tk.git\", branch = \"main\" }\n"
            "\n"
            "[build-dependencies]\n"
            "codegen = { git = \"https://example.com/cg.git\", rev = \"deadbeef\" }\n"
            "\n"
            "[registries.my-reg]\n"
            "index = \"file:///tmp/reg/index\"\n";

        const auto res = argo::manifest::parse_manifest(kFull);
        ctx.expect(res.has_value(), "full Cargo-parity manifest parses cleanly");
        if (res) {
            ctx.expect_eq(res->bins.size(), std::size_t{1}, "1 [[bin]]");
            ctx.expect_eq(res->bins[0].name, std::string("custom-cli"), "bin[0].name");
            ctx.expect_eq(res->bins[0].path.string(), std::string("src/cli_entry.cpp"),
                          "bin[0].path");
            ctx.expect_eq(res->examples.size(), std::size_t{1}, "1 [[example]]");
            ctx.expect_eq(res->benches.size(), std::size_t{1}, "1 [[bench]]");

            ctx.expect_eq(res->dependencies.size(), std::size_t{5}, "5 dependencies");
            ctx.expect_eq(res->dev_dependencies.size(), std::size_t{1}, "1 dev-dependency");
            ctx.expect_eq(res->build_dependencies.size(), std::size_t{1}, "1 build-dependency");

            // Sorted by key in std::map: argo-toml, json-mod, local-util, math-mod, net-mod
            ctx.expect(res->dependencies[0].name == "argo-toml" &&
                           res->dependencies[0].kind == argo::manifest::DependencyKind::Workspace,
                       "workspace dep parsed");
            ctx.expect(res->dependencies[1].name == "json-mod" &&
                           res->dependencies[1].kind == argo::manifest::DependencyKind::Registry &&
                           res->dependencies[1].version_req == "^1.2",
                       "registry shorthand dep parsed");
            ctx.expect(res->dependencies[2].name == "local-util" &&
                           res->dependencies[2].kind == argo::manifest::DependencyKind::Path &&
                           res->dependencies[2].path == "../local-util",
                       "path dep parsed");
            ctx.expect(res->dependencies[3].name == "math-mod" &&
                           res->dependencies[3].kind == argo::manifest::DependencyKind::Registry &&
                           res->dependencies[3].version_req == "~2.0.1" &&
                           res->dependencies[3].registry == "my-reg" &&
                           res->dependencies[3].package_name == "real-math",
                       "detailed registry dep with rename parsed");
            ctx.expect(res->dependencies[4].name == "net-mod" &&
                           res->dependencies[4].kind == argo::manifest::DependencyKind::Git &&
                           res->dependencies[4].git_url == "https://example.com/net.git" &&
                           res->dependencies[4].git_tag == "v0.4.0",
                       "git tag dep parsed");
            ctx.expect(res->dev_dependencies[0].git_branch == "main", "dev git branch dep parsed");
            ctx.expect(res->build_dependencies[0].git_rev == "deadbeef",
                       "build git rev dep parsed");

            ctx.expect(res->registries.contains("my-reg") &&
                           res->registries.at("my-reg") == "file:///tmp/reg/index",
                       "registry index parsed");
        }

        // Validation errors on git / targets / registries
        ctx.expect(
            !argo::manifest::parse_manifest(
                 "[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                 "[dependencies]\ng = { git = \"https://x\", tag = \"v1\", branch = \"b\" }\n")
                 .has_value(),
            "git dep with both tag and branch is rejected");
        ctx.expect(
            !argo::manifest::parse_manifest(
                 "[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                 "[dependencies]\ng = { git = \"https://x\", branch = \"b\", rev = \"abc\" }\n")
                 .has_value(),
            "git dep with both branch and rev is rejected");
        ctx.expect(!argo::manifest::parse_manifest(
                        "[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                        "[dependencies]\nw = { workspace = true, path = \"../x\" }\n")
                        .has_value(),
                   "workspace = true combined with path is rejected");
        ctx.expect(!argo::manifest::parse_manifest("[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                                                   "[[bin]]\nname = \"dup\"\npath = \"a.cpp\"\n"
                                                   "[[bin]]\nname = \"dup\"\npath = \"b.cpp\"\n")
                        .has_value(),
                   "duplicate [[bin]] target name rejected");
        ctx.expect(!argo::manifest::parse_manifest("[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                                                   "[registries.bad]\nindex = \"\"\n")
                        .has_value(),
                   "empty registry index rejected");
    }

    // 7. Virtual workspace + workspace inheritance resolution
    {
        constexpr std::string_view kWorkspaceRoot = "[workspace]\n"
                                                    "members = [\"crates/*\", \"tools/helper\"]\n"
                                                    "exclude = [\"crates/experimental\"]\n"
                                                    "default-members = [\"crates/argo-cli\"]\n"
                                                    "\n"
                                                    "[workspace.package]\n"
                                                    "version = \"0.2.0\"\n"
                                                    "edition = \"23\"\n"
                                                    "description = \"Shared description\"\n"
                                                    "license = \"Apache-2.0\"\n"
                                                    "\n"
                                                    "[workspace.dependencies]\n"
                                                    "argo-toml = { path = \"crates/argo-toml\" }\n"
                                                    "fmt-mod = \"^1.2\"\n";

        const auto ws_res = argo::manifest::parse_manifest(kWorkspaceRoot);
        ctx.expect(ws_res.has_value(), "virtual workspace manifest parses without [package]");
        if (ws_res) {
            ctx.expect(!ws_res->has_package, "virtual workspace has_package == false");
            ctx.expect(ws_res->workspace.has_value(), "workspace config present");
            if (ws_res->workspace) {
                const auto& ws = *ws_res->workspace;
                ctx.expect_eq(ws.members.size(), std::size_t{2}, "2 workspace members");
                ctx.expect_eq(ws.exclude.size(), std::size_t{1}, "1 workspace exclude");
                ctx.expect_eq(ws.default_members.size(), std::size_t{1}, "1 default-member");
                ctx.expect(ws.package_defaults.version == std::optional<std::string>("0.2.0"),
                           "workspace.package.version");
                ctx.expect_eq(ws.dependencies.size(), std::size_t{2}, "2 workspace deps");

                // Member inheriting package metadata + workspace deps
                constexpr std::string_view kMember = "[package]\n"
                                                     "name = \"argo-cli\"\n"
                                                     "version = { workspace = true }\n"
                                                     "edition = { workspace = true }\n"
                                                     "description = { workspace = true }\n"
                                                     "license = { workspace = true }\n"
                                                     "\n"
                                                     "[dependencies]\n"
                                                     "argo-toml = { workspace = true }\n"
                                                     "fmt-mod = { workspace = true }\n";

                auto mem = argo::manifest::parse_manifest(kMember);
                ctx.expect(mem.has_value(), "workspace member manifest parses");
                if (mem) {
                    ctx.expect(mem->package.inherit_version && mem->package.inherit_edition &&
                                   mem->package.inherit_description && mem->package.inherit_license,
                               "member inheritance flags set");

                    const auto resolved = argo::manifest::resolve_workspace_inheritance(
                        *mem, ws, std::filesystem::path("/repo/root"));
                    ctx.expect(resolved.has_value(), "resolve_workspace_inheritance succeeds");
                    ctx.expect_eq(mem->package.version, std::string("0.2.0"), "inherited version");
                    ctx.expect_eq(mem->package.edition, std::string("23"), "inherited edition");
                    ctx.expect_eq(mem->package.description, std::string("Shared description"),
                                  "inherited description");
                    ctx.expect_eq(mem->package.license, std::string("Apache-2.0"),
                                  "inherited license");
                    ctx.expect(!mem->package.inherit_version && !mem->package.inherit_edition,
                               "inheritance flags cleared after resolution");

                    ctx.expect(mem->dependencies[0].kind == argo::manifest::DependencyKind::Path &&
                                   mem->dependencies[0].path == "/repo/root/crates/argo-toml",
                               "inherited path dep resolved relative to workspace root");
                    ctx.expect(mem->dependencies[1].kind ==
                                       argo::manifest::DependencyKind::Registry &&
                                   mem->dependencies[1].version_req == "^1.2",
                               "inherited registry dep resolved");
                }

                // Missing workspace dependency produces error
                auto bad_mem = argo::manifest::parse_manifest(
                    "[package]\nname = \"x\"\nversion = \"0.1.0\"\n"
                    "[dependencies]\nunknown = { workspace = true }\n");
                ctx.expect(bad_mem.has_value(), "bad_mem parses before inheritance resolution");
                if (bad_mem) {
                    ctx.expect(!argo::manifest::resolve_workspace_inheritance(
                                    *bad_mem, ws, std::filesystem::path("/repo/root"))
                                    .has_value(),
                               "missing workspace dep fails resolve_workspace_inheritance");
                }
            }
        }

        // [workspace.dependencies] cannot itself use workspace = true
        ctx.expect(
            !argo::manifest::parse_manifest("[workspace]\nmembers = []\n"
                                            "[workspace.dependencies]\na = { workspace = true }\n")
                 .has_value(),
            "workspace.dependencies cannot specify workspace = true");
    }

    // 8. v0.4/v0.5 additions: [lib], [features], dep features/default-features/optional,
    //    [profile.*].lto, [build].cas/cas_max_mb, and sparse+ registry URLs
    {
        constexpr std::string_view kV04V05 =
            "[package]\n"
            "name = \"modern-lib\"\n"
            "version = \"0.4.0\"\n"
            "\n"
            "[lib]\n"
            "name = \"modern_c_abi\"\n"
            "path = \"src/lib.cppm\"\n"
            "crate-type = [\"lib\", \"staticlib\", \"cdylib\"]\n"
            "\n"
            "[features]\n"
            "default = [\"json\"]\n"
            "json = [\"dep:simd-json\"]\n"
            "tls = [\"net-mod/tls\"]\n"
            "diag = [\"net-mod?/verbose\"]\n"
            "\n"
            "[dependencies]\n"
            "net-mod = { version = \"^1.0\", default-features = false, features = [\"ipv6\"] }\n"
            "simd-json = { version = \"^0.4\", optional = true }\n"
            "util-mod = { path = \"../util\", default_features = false }\n"
            "\n"
            "[profile.dev]\n"
            "lto = false\n"
            "\n"
            "[profile.release]\n"
            "lto = \"thin\"\n"
            "\n"
            "[build]\n"
            "cas = true\n"
            "cas_max_mb = 4096\n"
            "\n"
            "[registries.sparse-https]\n"
            "index = \"sparse+https://index.example.org/\"\n"
            "\n"
            "[registries.sparse-http]\n"
            "index = \"sparse+http://localhost:8080/index/\"\n"
            "\n"
            "[registries.sparse-file]\n"
            "index = \"sparse+file:///tmp/sparse-index/\"\n";

        const auto res = argo::manifest::parse_manifest(kV04V05);
        ctx.expect(res.has_value(), "v0.4/v0.5 manifest parses cleanly");
        if (res) {
            ctx.expect_eq(res->lib.name, std::string("modern_c_abi"), "lib.name");
            ctx.expect_eq(res->lib.path.string(), std::string("src/lib.cppm"), "lib.path");
            ctx.expect_eq(res->lib.crate_types.size(), std::size_t{3}, "3 crate_types");
            ctx.expect(res->lib.has_crate_type("lib") && res->lib.has_crate_type("staticlib") &&
                           res->lib.has_crate_type("cdylib"),
                       "lib has all 3 crate types");

            ctx.expect_eq(res->features.size(), std::size_t{4}, "4 [features] entries");
            ctx.expect(res->features.contains("default") &&
                           res->features.at("default") == std::vector<std::string>{"json"},
                       "default feature parsed");
            ctx.expect(res->features.contains("json") &&
                           res->features.at("json") == std::vector<std::string>{"dep:simd-json"},
                       "dep: feature parsed");

            // Dependencies sorted by key: net-mod, simd-json, util-mod
            ctx.expect_eq(res->dependencies.size(), std::size_t{3}, "3 deps");
            if (res->dependencies.size() == 3) {
                ctx.expect_eq(res->dependencies[0].name, std::string("net-mod"), "dep[0] net-mod");
                ctx.expect(!res->dependencies[0].default_features,
                           "net-mod default-features == false");
                ctx.expect(!res->dependencies[0].optional, "net-mod optional == false");
                ctx.expect(res->dependencies[0].features == std::vector<std::string>{"ipv6"},
                           "net-mod features == [ipv6]");

                ctx.expect_eq(res->dependencies[1].name, std::string("simd-json"),
                              "dep[1] simd-json");
                ctx.expect(res->dependencies[1].default_features,
                           "simd-json default-features defaults to true");
                ctx.expect(res->dependencies[1].optional, "simd-json optional == true");

                ctx.expect_eq(res->dependencies[2].name, std::string("util-mod"),
                              "dep[2] util-mod");
                ctx.expect(!res->dependencies[2].default_features,
                           "util-mod default_features == false");
            }

            ctx.expect_eq(res->dev_profile.lto, std::string("off"), "dev lto = false -> off");
            ctx.expect_eq(res->release_profile.lto, std::string("thin"), "release lto == thin");
            ctx.expect(res->build.cas, "build.cas == true");
            ctx.expect_eq(res->build.cas_max_mb, std::size_t{4096}, "build.cas_max_mb == 4096");
            ctx.expect_eq(res->registries.at("sparse-https"),
                          std::string("sparse+https://index.example.org/"), "sparse+https URL");
            ctx.expect_eq(res->registries.at("sparse-http"),
                          std::string("sparse+http://localhost:8080/index/"), "sparse+http URL");
            ctx.expect_eq(res->registries.at("sparse-file"),
                          std::string("sparse+file:///tmp/sparse-index/"), "sparse+file URL");
        }

        // Default [lib], [build].cas/cas_max_mb, and [profile.*].lto values
        const auto defaults =
            argo::manifest::parse_manifest("[package]\nname = \"d\"\nversion = \"0.1.0\"\n");
        ctx.expect(defaults.has_value(), "minimal manifest defaults parse");
        if (defaults) {
            ctx.expect(defaults->lib.crate_types == std::vector<std::string>{"lib"},
                       "default crate_types == {lib}");
            ctx.expect(!defaults->build.cas, "default build.cas == false");
            ctx.expect_eq(defaults->build.cas_max_mb, std::size_t{2048},
                          "default build.cas_max_mb == 2048");
            ctx.expect(defaults->dev_profile.lto.empty() && defaults->release_profile.lto.empty(),
                       "default profile lto is empty");
        }

        // crate_types underscore alias & lto = true -> "fat"
        const auto alias_res =
            argo::manifest::parse_manifest("[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                                           "[lib]\ncrate_types = [\"staticlib\"]\n"
                                           "[profile.release]\nlto = true\n");
        ctx.expect(alias_res.has_value(), "crate_types alias & lto = true parse");
        if (alias_res) {
            ctx.expect(alias_res->lib.crate_types == std::vector<std::string>{"staticlib"},
                       "crate_types alias parsed");
            ctx.expect_eq(alias_res->release_profile.lto, std::string("fat"),
                          "lto = true maps to fat");
        }

        // Workspace inheritance merges member features additively & preserves optional
        const auto ws_base =
            argo::manifest::parse_manifest("[workspace]\nmembers = [\"m\"]\n"
                                           "[workspace.dependencies]\n"
                                           "net = { version = \"^1.0\", features = [\"base\"] }\n");
        auto ws_mem = argo::manifest::parse_manifest(
            "[package]\nname = \"m\"\nversion = \"0.1.0\"\n"
            "[dependencies]\n"
            "net = { workspace = true, features = [\"tls\", \"base\"], optional = true, "
            "default-features = false }\n");
        ctx.expect(ws_base.has_value() && ws_mem.has_value(), "ws feature inheritance parses");
        if (ws_base && ws_base->workspace && ws_mem) {
            const auto inh =
                argo::manifest::resolve_workspace_inheritance(*ws_mem, *ws_base->workspace, "/ws");
            ctx.expect(inh.has_value(), "ws feature inheritance resolves");
            if (inh && ws_mem->dependencies.size() == 1) {
                const auto& d = ws_mem->dependencies[0];
                ctx.expect(d.features == std::vector<std::string>{"base", "tls"},
                           "workspace dep features merged additively without duplicates");
                ctx.expect(!d.default_features, "member default-features = false preserved");
                ctx.expect(d.optional, "member optional = true preserved");
            }
        }

        // Negative validation cases
        ctx.expect(!argo::manifest::parse_manifest("[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                                                   "[lib]\ncrate-type = [\"dylib\"]\n")
                        .has_value(),
                   "unknown crate-type rejected");
        ctx.expect(!argo::manifest::parse_manifest("[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                                                   "[lib]\ncrate-type = [\"lib\", \"lib\"]\n")
                        .has_value(),
                   "duplicate crate-type rejected");
        ctx.expect(!argo::manifest::parse_manifest("[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                                                   "[lib]\ncrate-type = []\n")
                        .has_value(),
                   "empty crate-type array rejected");
        ctx.expect(!argo::manifest::parse_manifest(
                        "[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                        "[lib]\ncrate-type = [\"lib\"]\ncrate_types = [\"cdylib\"]\n")
                        .has_value(),
                   "specifying both crate-type and crate_types rejected");
        ctx.expect(!argo::manifest::parse_manifest(
                        "[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                        "[dev-dependencies]\nfoo = { version = \"^1.0\", optional = true }\n")
                        .has_value(),
                   "optional = true in [dev-dependencies] rejected");
        ctx.expect(!argo::manifest::parse_manifest(
                        "[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                        "[build-dependencies]\nfoo = { version = \"^1.0\", optional = true }\n")
                        .has_value(),
                   "optional = true in [build-dependencies] rejected");
        ctx.expect(!argo::manifest::parse_manifest(
                        "[workspace]\nmembers = []\n"
                        "[workspace.dependencies]\nfoo = { version = \"^1.0\", optional = true }\n")
                        .has_value(),
                   "optional = true in [workspace.dependencies] rejected");
        ctx.expect(
            !argo::manifest::parse_manifest("[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                                            "[dependencies]\n"
                                            "foo = { version = \"^1.0\", default-features = false, "
                                            "default_features = true }\n")
                 .has_value(),
            "specifying both default-features and default_features rejected");
        ctx.expect(!argo::manifest::parse_manifest("[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                                                   "[profile.release]\nlto = \"ultra\"\n")
                        .has_value(),
                   "invalid profile.lto rejected");
        ctx.expect(!argo::manifest::parse_manifest("[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                                                   "[build]\ncas = \"yes\"\n")
                        .has_value(),
                   "non-bool build.cas rejected");
        ctx.expect(!argo::manifest::parse_manifest("[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                                                   "[build]\ncas_max_mb = 8\n")
                        .has_value(),
                   "build.cas_max_mb < 16 rejected");
        ctx.expect(!argo::manifest::parse_manifest(
                        "[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                        "[registries.bad]\nindex = \"sparse+ftp://example.org/\"\n")
                        .has_value(),
                   "invalid sparse+ scheme rejected");
        ctx.expect(
            !argo::manifest::parse_manifest("[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                                            "[registries.bad]\nindex = \"sparse+https://\"\n")
                 .has_value(),
            "empty sparse+https:// URL rejected");
        ctx.expect(!argo::manifest::parse_manifest("[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                                                   "[features]\n\"-bad\" = []\n")
                        .has_value(),
                   "feature name starting with hyphen rejected");
    }

    // 9. [build] link_search/link_dirs, links/link_libs, link_flags & [profile.*].link_flags
    {
        constexpr std::string_view kLinkConfig =
            "[package]\n"
            "name = \"linker-app\"\n"
            "version = \"0.1.0\"\n"
            "\n"
            "[build]\n"
            "link_search = [\"/opt/sdk/lib\", \"third_party/lib\"]\n"
            "link_dirs = [\"vendor/lib\"]\n"
            "links = [\"ssl\", \"crypto\"]\n"
            "link_libs = [\":libfoo.so\", \"pthread\"]\n"
            "link_flags = [\"-Wl,-rpath,$ORIGIN/lib\", \"-Wl,--as-needed\"]\n"
            "rpath = true\n"
            "\n"
            "[profile.dev]\n"
            "link_flags = [\"-fsanitize=address\"]\n"
            "\n"
            "[profile.release]\n"
            "link_flags = [\"-Wl,--gc-sections\", \"-s\"]\n";

        const auto res = argo::manifest::parse_manifest(kLinkConfig);
        ctx.expect(res.has_value(), "manifest with link_search/link_dirs/link_libs/link_flags parses");
        if (res) {
            ctx.expect(res->warnings.empty(), "valid manifest with link fields produces no warnings");
            ctx.expect(res->build.link_dirs ==
                           std::vector<std::string>{"/opt/sdk/lib", "third_party/lib", "vendor/lib"},
                       "link_search and link_dirs merge in order into build.link_dirs");
            ctx.expect(res->build.links ==
                           std::vector<std::string>{"ssl", "crypto", ":libfoo.so", "pthread"},
                       "links and link_libs merge in order into build.links");
            ctx.expect(res->build.link_flags ==
                           std::vector<std::string>{"-Wl,-rpath,$ORIGIN/lib", "-Wl,--as-needed"},
                       "build.link_flags parsed");
            ctx.expect(res->build.rpath, "build.rpath = true parsed");
            ctx.expect(res->dev_profile.link_flags ==
                           std::vector<std::string>{"-fsanitize=address"},
                       "profile.dev.link_flags parsed");
            ctx.expect(res->release_profile.link_flags ==
                           std::vector<std::string>{"-Wl,--gc-sections", "-s"},
                       "profile.release.link_flags parsed");
        }

        // Non-string-array values rejected
        ctx.expect(!argo::manifest::parse_manifest(
                        "[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                        "[build]\nlink_search = \"/opt/lib\"\n")
                        .has_value(),
                   "non-array build.link_search rejected");
        ctx.expect(!argo::manifest::parse_manifest(
                        "[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                        "[build]\nlink_dirs = [123]\n")
                        .has_value(),
                   "non-string build.link_dirs rejected");
        ctx.expect(!argo::manifest::parse_manifest(
                        "[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                        "[build]\nlink_libs = \"ssl\"\n")
                        .has_value(),
                   "non-array build.link_libs rejected");
        ctx.expect(!argo::manifest::parse_manifest(
                        "[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                        "[build]\nlink_flags = \"-Wl,-rpath\"\n")
                        .has_value(),
                   "non-array build.link_flags rejected");
        ctx.expect(!argo::manifest::parse_manifest(
                        "[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                        "[build]\nrpath = \"yes\"\n")
                        .has_value(),
                   "non-bool build.rpath rejected");
        ctx.expect(!argo::manifest::parse_manifest(
                        "[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                        "[profile.dev]\nlink_flags = \"-fsanitize=address\"\n")
                        .has_value(),
                   "non-array profile.dev.link_flags rejected");
        ctx.expect(!argo::manifest::parse_manifest(
                        "[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                        "[profile.release]\nlink_flags = [42]\n")
                        .has_value(),
                   "non-string profile.release.link_flags rejected");
    }

    // 10. Unknown key / unknown section warnings (warn-only, never fail parsing)
    {
        const auto clean = argo::manifest::parse_manifest("[package]\n"
                                                          "name = \"clean\"\n"
                                                          "version = \"0.1.0\"\n"
                                                          "[build]\n"
                                                          "links = [\"m\"]\n"
                                                          "[profile.dev]\n"
                                                          "opt_level = 0\n"
                                                          "[dependencies]\n"
                                                          "foo = { version = \"^1.0\" }\n");
        ctx.expect(clean.has_value(), "clean manifest parses");
        if (clean) {
            ctx.expect(clean->warnings.empty(), "clean manifest has zero warnings");
        }

        constexpr std::string_view kUnknowns =
            "stray_top = true\n"
            "\n"
            "[package]\n"
            "name = \"warn-app\"\n"
            "version = \"0.1.0\"\n"
            "authors = [\"Ada\"]\n"
            "\n"
            "[build]\n"
            "linker_flags = [\"-s\"]\n"
            "\n"
            "[profile.dev]\n"
            "strip = true\n"
            "\n"
            "[profile.custom]\n"
            "opt_level = 2\n"
            "\n"
            "[dependencies]\n"
            "foo = { version = \"^1.0\", bogus_opt = true }\n"
            "\n"
            "[mystery_section]\n"
            "x = 1\n";

        const auto res = argo::manifest::parse_manifest(kUnknowns);
        ctx.expect(res.has_value(), "manifest with unknown keys still parses successfully");
        if (res) {
            const auto has_warning = [&res](std::string_view needle) {
                return std::ranges::any_of(res->warnings, [needle](const std::string& w) {
                    return w.find(needle) != std::string::npos;
                });
            };
            ctx.expect(has_warning("unknown key 'stray_top' in Argo.toml"),
                       "warns on unknown top-level scalar key");
            ctx.expect(has_warning("unknown key 'mystery_section' in Argo.toml"),
                       "warns on unknown top-level section");
            ctx.expect(has_warning("unknown key 'package.authors' in Argo.toml"),
                       "warns on unknown [package] key");
            ctx.expect(has_warning("unknown key 'build.linker_flags' in Argo.toml"),
                       "warns on unknown [build] key");
            ctx.expect(has_warning("unknown key 'profile.dev.strip' in Argo.toml"),
                       "warns on unknown [profile.dev] key");
            ctx.expect(has_warning("unknown key 'profile.custom' in Argo.toml"),
                       "warns on unknown [profile] sub-table");
            ctx.expect(has_warning("unknown key 'dependencies.foo.bogus_opt' in Argo.toml"),
                       "warns on unknown dependency table key");
            ctx.expect_eq(res->warnings.size(), std::size_t{7}, "exact warning count == 7");
        }
    }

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

    // 14. TargetContext, host_target_context, and Cargo-style `cfg(...)` parser & evaluator
    {
        using argo::manifest::evaluate_cfg;
        using argo::manifest::host_target_context;
        using argo::manifest::TargetContext;
        using argo::manifest::validate_cfg_expr;

        const auto host_default = host_target_context();
        ctx.expect(!host_default.os.empty() && !host_default.arch.empty(),
                   "host_target_context populates os and arch");
        ctx.expect(host_default.compiler.empty(),
                   "host_target_context() leaves compiler empty when omitted");
        const auto host_msvc = host_target_context("msvc");
        ctx.expect_eq(host_msvc.compiler, std::string("msvc"),
                      "host_target_context(\"msvc\") sets compiler");
#ifdef _WIN32
        ctx.expect_eq(host_default.os, std::string("windows"), "Windows host os == windows");
#elif defined(__APPLE__)
        ctx.expect_eq(host_default.os, std::string("macos"), "macOS host os == macos");
#elif defined(__linux__)
        ctx.expect_eq(host_default.os, std::string("linux"), "Linux host os == linux");
#endif

        const TargetContext win_msvc{"windows", "x86_64", "msvc"};
        const TargetContext win_clang{"windows", "x86_64", "clang"};
        const TargetContext win_clang_cl{"windows", "aarch64", "clang-cl"};
        const TargetContext lin_gcc{"linux", "x86_64", "gcc"};
        const TargetContext mac_clang{"macos", "aarch64", "clang"};

        const auto eval_eq = [&ctx](std::string_view expr, const TargetContext& target,
                                    bool expected, std::string_view label) {
            const auto res = evaluate_cfg(expr, target);
            ctx.expect(res.has_value() && *res == expected, label);
        };

        // Bare predicates: OS, family, compiler, arch
        eval_eq("cfg(windows)", win_msvc, true, "cfg(windows) true on windows");
        eval_eq("cfg(windows)", lin_gcc, false, "cfg(windows) false on linux");
        eval_eq("cfg(unix)", lin_gcc, true, "cfg(unix) true on linux");
        eval_eq("cfg(unix)", mac_clang, true, "cfg(unix) true on macos");
        eval_eq("cfg(unix)", win_msvc, false, "cfg(unix) false on windows");
        eval_eq("cfg(linux)", lin_gcc, true, "cfg(linux) true on linux");
        eval_eq("cfg(linux)", mac_clang, false, "cfg(linux) false on macos");
        eval_eq("cfg(macos)", mac_clang, true, "cfg(macos) true on macos");
        eval_eq("cfg(msvc)", win_msvc, true, "cfg(msvc) true on msvc");
        eval_eq("cfg(clang)", win_clang, true, "cfg(clang) true on clang");
        eval_eq("cfg(clang)", win_clang_cl, false, "cfg(clang) does not match clang-cl");
        eval_eq("cfg(clang-cl)", win_clang_cl, true, "cfg(clang-cl) matches clang-cl");
        eval_eq("cfg(gcc)", lin_gcc, true, "cfg(gcc) matches gcc");
        eval_eq("cfg(x86_64)", win_msvc, true, "cfg(x86_64) matches x86_64");
        eval_eq("cfg(aarch64)", mac_clang, true, "cfg(aarch64) matches aarch64");
        eval_eq("cfg(aarch64)", win_msvc, false, "cfg(aarch64) false on x86_64");

        // Key-value predicates
        eval_eq("cfg(target_os = \"windows\")", win_msvc, true, "target_os = windows");
        eval_eq("cfg(target_os = 'linux')", lin_gcc, true, "single-quoted target_os = linux");
        eval_eq("cfg(target_os = \"freebsd\")", lin_gcc, false, "unmatched target_os = freebsd");
        eval_eq("cfg(target_arch = \"aarch64\")", win_clang_cl, true, "target_arch = aarch64");
        eval_eq("cfg(compiler = \"clang-cl\")", win_clang_cl, true, "compiler = clang-cl");
        eval_eq("cfg(target_family = \"windows\")", win_clang, true, "target_family = windows");
        eval_eq("cfg(target_family = \"unix\")", mac_clang, true, "target_family = unix on macos");
        eval_eq("cfg(target_family = \"unix\")", win_msvc, false,
                "target_family = unix false on windows");

        // Arbitrary nested boolean combinators: all(), any(), not()
        eval_eq("cfg(all(windows, msvc))", win_msvc, true, "all(windows, msvc) true");
        eval_eq("cfg(all(windows, msvc))", win_clang, false, "all(windows, msvc) false on clang");
        eval_eq("cfg(any(msvc, clang-cl))", win_clang_cl, true, "any(msvc, clang-cl) true");
        eval_eq("cfg(any(msvc, clang-cl))", lin_gcc, false, "any(msvc, clang-cl) false on gcc");
        eval_eq("cfg(not(windows))", lin_gcc, true, "not(windows) true on linux");
        eval_eq("cfg(not(windows))", win_msvc, false, "not(windows) false on windows");
        eval_eq("cfg(all(unix, any(clang, gcc), not(target_arch = \"x86_64\")))", mac_clang, true,
                "deeply nested all/any/not evaluates true on macos aarch64 clang");
        eval_eq("cfg(all(unix, any(clang, gcc), not(target_arch = \"x86_64\")))", lin_gcc, false,
                "deeply nested all/any/not evaluates false on linux x86_64 gcc");
        eval_eq("cfg(not(any(windows, compiler = \"msvc\")))", lin_gcc, true,
                "not(any(...)) evaluates cleanly");

        // Strict validation errors
        ctx.expect(!validate_cfg_expr("").has_value(), "empty cfg rejected");
        ctx.expect(!validate_cfg_expr("windows").has_value(), "bare expr without cfg() rejected");
        ctx.expect(!validate_cfg_expr("cfg()").has_value(), "empty cfg() rejected");
        ctx.expect(!validate_cfg_expr("cfg(win32)").has_value(), "unknown bare predicate rejected");
        ctx.expect(!validate_cfg_expr("cfg(target_os)").has_value(),
                   "kv key without '=' rejected");
        ctx.expect(!validate_cfg_expr("cfg(windows = \"1\")").has_value(),
                   "bare predicate used with '=' rejected");
        ctx.expect(!validate_cfg_expr("cfg(bogus_key = \"x\")").has_value(),
                   "unknown kv key rejected");
        ctx.expect(!validate_cfg_expr("cfg(target_os = \"\")").has_value(),
                   "empty kv value rejected");
        ctx.expect(!validate_cfg_expr("cfg(target_family = \"linux\")").has_value(),
                   "invalid target_family value rejected");
        ctx.expect(!validate_cfg_expr("cfg(target_os = windows)").has_value(),
                   "unquoted kv value rejected");
        ctx.expect(!validate_cfg_expr("cfg(all())").has_value(), "empty all() rejected");
        ctx.expect(!validate_cfg_expr("cfg(any())").has_value(), "empty any() rejected");
        ctx.expect(!validate_cfg_expr("cfg(not())").has_value(), "empty not() rejected");
        ctx.expect(!validate_cfg_expr("cfg(not(windows, unix))").has_value(),
                   "multi-arg not() rejected");
        ctx.expect(!validate_cfg_expr("cfg(all(windows,))").has_value(),
                   "trailing comma in all() rejected");
        ctx.expect(!validate_cfg_expr("cfg(windows) extra").has_value(),
                   "trailing garbage rejected");
        ctx.expect(!validate_cfg_expr("cfg(all(windows)").has_value(),
                   "unclosed paren rejected");
        ctx.expect(!validate_cfg_expr("cfg(foo(windows))").has_value(),
                   "unknown combinator rejected");
    }

    // 15. `[target.'cfg(...)'.*]` deferred parsing, active-target merging, and workspace deps
    {
        constexpr std::string_view kTargetManifest =
            "[package]\n"
            "name = \"xplat-app\"\n"
            "version = \"0.1.0\"\n"
            "\n"
            "[build]\n"
            "flags = [\"-DCOMMON=1\"]\n"
            "links = [\"common\"]\n"
            "\n"
            "[profile.dev]\n"
            "opt_level = 1\n"
            "debug = true\n"
            "flags = [\"-DBASE_DEV\"]\n"
            "\n"
            "[dependencies]\n"
            "core-lib = { path = \"../core\" }\n"
            "\n"
            "[lints.cxx]\n"
            "all = \"warn\"\n"
            "\n"
            "[target.'cfg(windows)'.build]\n"
            "defines = [\"WIN32_LEAN_AND_MEAN\"]\n"
            "links = [\"ws2_32\", \"advapi32\"]\n"
            "exclude = [\"src/posix_*.cpp\"]\n"
            "\n"
            "[target.'cfg(all(windows, msvc))'.profile.dev]\n"
            "crt = \"static\"\n"
            "flags = [\"/Zi\"]\n"
            "\n"
            "[target.'cfg(all(unix, clang))'.profile.dev]\n"
            "flags = [\"-fsanitize=address\"]\n"
            "\n"
            "[target.\"cfg(windows)\".dependencies]\n"
            "win-net = { path = \"../win-net\" }\n"
            "\n"
            "[target.'cfg(unix)'.dependencies]\n"
            "posix-net = { path = \"../posix-net\" }\n"
            "\n"
            "[target.'cfg(windows)'.dev-dependencies]\n"
            "win-test = { path = \"../win-test\" }\n"
            "\n"
            "[target.'cfg(windows)'.build-dependencies]\n"
            "win-gen = { path = \"../win-gen\" }\n"
            "\n"
            "[target.'cfg(msvc)'.lints.cxx]\n"
            "4996 = \"allow\"\n"
            "shadow = \"deny\"\n";

        const auto parsed = argo::manifest::parse_manifest(kTargetManifest);
        ctx.expect(parsed.has_value(), "manifest with [target.'cfg(...)'.*] parses cleanly");
        if (parsed) {
            ctx.expect(parsed->warnings.empty(),
                       "valid [target.'cfg(...)'.*] emits zero unknown-key warnings");
            ctx.expect(!parsed->target_overrides.empty(),
                       "target_overrides preserved without premature evaluation");
            // Base manifest must NOT yet contain target-specific deps/links before apply!
            ctx.expect_eq(parsed->dependencies.size(), std::size_t{1},
                          "base dependencies unchanged before apply_target_overrides");
            ctx.expect_eq(parsed->build.links.size(), std::size_t{1},
                          "base build.links unchanged before apply_target_overrides");

            // Apply for Windows + MSVC
            const argo::manifest::TargetContext win_msvc{"windows", "x86_64", "msvc"};
            const auto win_m = argo::manifest::apply_target_overrides(*parsed, win_msvc);
            ctx.expect(win_m.target_overrides.empty(),
                       "apply_target_overrides clears resolved target_overrides for idempotence");
            ctx.expect(win_m.build.links ==
                           std::vector<std::string>{"common", "ws2_32", "advapi32"},
                       "Windows build.links merged deterministically");
            ctx.expect(win_m.build.defines == std::vector<std::string>{"WIN32_LEAN_AND_MEAN"},
                       "Windows build.defines merged");
            ctx.expect(win_m.build.exclude == std::vector<std::string>{"src/posix_*.cpp"},
                       "Windows build.exclude merged");
            ctx.expect_eq(win_m.dev_profile.opt_level, 1,
                          "unset scalar opt_level preserved when merging target profile");
            ctx.expect_eq(win_m.dev_profile.crt, std::string("static"),
                          "MSVC target profile overlays crt = static");
            ctx.expect(win_m.dev_profile.flags == std::vector<std::string>{"-DBASE_DEV", "/Zi"},
                       "MSVC target profile appends flags");
            ctx.expect_eq(win_m.dependencies.size(), std::size_t{2},
                          "active-target semantics: core-lib + win-net only (no posix-net)");
            ctx.expect(win_m.dependencies[1].name == "win-net",
                       "win-net merged for Windows target");
            ctx.expect_eq(win_m.dev_dependencies.size(), std::size_t{1},
                          "win-test merged into dev_dependencies");
            ctx.expect_eq(win_m.build_dependencies.size(), std::size_t{1},
                          "win-gen merged into build_dependencies");
            ctx.expect(win_m.lints.cxx.at("4996") == "allow" &&
                           win_m.lints.cxx.at("shadow") == "deny",
                       "MSVC target lints merged");

            // Idempotence: applying again does NOT duplicate flags
            const auto win_m2 = argo::manifest::apply_target_overrides(win_m, win_msvc);
            ctx.expect(win_m2.build.links == win_m.build.links,
                       "second apply_target_overrides is idempotent");

            // Apply for Linux + Clang
            const argo::manifest::TargetContext lin_clang{"linux", "x86_64", "clang"};
            const auto lin_m = argo::manifest::apply_target_overrides(*parsed, lin_clang);
            ctx.expect(lin_m.build.links == std::vector<std::string>{"common"},
                       "Linux skips Windows build.links");
            ctx.expect(lin_m.dev_profile.flags ==
                           std::vector<std::string>{"-DBASE_DEV", "-fsanitize=address"},
                       "Linux+Clang applies unix+clang profile flags");
            ctx.expect(lin_m.dev_profile.crt.empty(), "Linux+Clang leaves crt empty");
            ctx.expect_eq(lin_m.dependencies.size(), std::size_t{2},
                          "Linux merges core-lib + posix-net only (no win-net)");
            ctx.expect(lin_m.dependencies[1].name == "posix-net",
                       "posix-net merged for Linux target");
            ctx.expect(lin_m.dev_dependencies.empty(), "Linux excludes win-test dev-dep");
            ctx.expect(!lin_m.lints.cxx.contains("4996"), "Linux excludes MSVC target lints");
        }

        // Invalid cfg(...) in [target.'...'] rejected at parse time
        ctx.expect(!argo::manifest::parse_manifest(
                        "[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                        "[target.'cfg(not_a_real_pred)'.build]\nlinks = [\"x\"]\n")
                        .has_value(),
                   "unknown cfg predicate in [target] rejected by parse_manifest");
        ctx.expect(!argo::manifest::parse_manifest(
                        "[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                        "[target.'raw_key'.build]\nlinks = [\"x\"]\n")
                        .has_value(),
                   "non-cfg() key in [target] rejected by parse_manifest");

        // Unknown key inside [target.'cfg(windows)'.build] produces warning
        const auto warn_t = argo::manifest::parse_manifest(
            "[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
            "[target.'cfg(windows)'.build]\ntypo_key = [\"x\"]\n");
        ctx.expect(warn_t.has_value() && !warn_t->warnings.empty(),
                   "unknown key inside [target.'cfg(windows)'.build] emits warning");

        // Workspace inheritance resolves `{ workspace = true }` inside target dependencies
        const auto ws_root = argo::manifest::parse_manifest(
            "[workspace]\nmembers = [\"m\"]\n"
            "[workspace.dependencies]\nwin-dep = { path = \"crates/win-dep\" }\n");
        auto ws_mem = argo::manifest::parse_manifest(
            "[package]\nname = \"m\"\nversion = \"0.1.0\"\n"
            "[target.'cfg(windows)'.dependencies]\nwin-dep = { workspace = true }\n");
        ctx.expect(ws_root.has_value() && ws_root->workspace.has_value() && ws_mem.has_value(),
                   "workspace + target workspace dep manifests parse");
        if (ws_root && ws_root->workspace && ws_mem) {
            ctx.expect(
                argo::manifest::resolve_workspace_inheritance(*ws_mem, *ws_root->workspace, "/ws")
                    .has_value(),
                "resolve_workspace_inheritance resolves target workspace dep");
            const auto applied = argo::manifest::apply_target_overrides(
                *ws_mem, argo::manifest::TargetContext{"windows", "x86_64", "msvc"});
            ctx.expect_eq(applied.dependencies.size(), std::size_t{1},
                          "resolved target workspace dep merged for windows");
            if (applied.dependencies.size() == 1) {
                ctx.expect(applied.dependencies[0].kind == argo::manifest::DependencyKind::Path,
                           "target workspace dep resolved to Path");
            }
        }
    }

    // 16. `[profile.*].crt` (including `[workspace.profile.*]`) & MSVC `[lints.cxx]` translation
    {
        // Valid crt values
        const auto crt_m = argo::manifest::parse_manifest(
            "[package]\nname = \"crt-demo\"\nversion = \"0.1.0\"\n"
            "[profile.dev]\ncrt = \"dynamic\"\n"
            "[profile.release]\ncrt = \"static\"\n");
        ctx.expect(crt_m.has_value(), "manifest with profile.crt parses cleanly");
        if (crt_m) {
            ctx.expect(crt_m->warnings.empty(), "profile.crt emits zero unknown-key warnings");
            ctx.expect_eq(crt_m->dev_profile.crt, std::string("dynamic"),
                          "dev_profile.crt == dynamic");
            ctx.expect_eq(crt_m->release_profile.crt, std::string("static"),
                          "release_profile.crt == static");
        }

        // Invalid crt values rejected
        ctx.expect(!argo::manifest::parse_manifest(
                        "[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                        "[profile.dev]\ncrt = \"mt\"\n")
                        .has_value(),
                   "invalid profile.dev.crt rejected");
        ctx.expect(!argo::manifest::parse_manifest(
                        "[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                        "[profile.release]\ncrt = true\n")
                        .has_value(),
                   "non-string profile.release.crt rejected");

        // Workspace [workspace.profile.*] inheritance of crt
        const auto ws_prof = argo::manifest::parse_manifest(
            "[workspace]\nmembers = [\"m\"]\n"
            "[workspace.profile.dev]\ncrt = \"dynamic\"\n"
            "[workspace.profile.release]\ncrt = \"static\"\nopt_level = 3\n");
        auto mem_prof = argo::manifest::parse_manifest(
            "[package]\nname = \"m\"\nversion = \"0.1.0\"\n");
        ctx.expect(ws_prof.has_value() && ws_prof->workspace.has_value() && mem_prof.has_value(),
                   "[workspace.profile.*] with crt parses cleanly");
        if (ws_prof && ws_prof->workspace && mem_prof) {
            ctx.expect(ws_prof->warnings.empty(),
                       "[workspace.profile.*] emits zero unknown-key warnings");
            ctx.expect(argo::manifest::resolve_workspace_inheritance(
                           *mem_prof, *ws_prof->workspace, "/ws")
                           .has_value(),
                       "member inherits [workspace.profile.*]");
            ctx.expect_eq(mem_prof->dev_profile.crt, std::string("dynamic"),
                          "member inherits workspace dev crt");
            ctx.expect_eq(mem_prof->release_profile.crt, std::string("static"),
                          "member inherits workspace release crt");
        }

        // MSVC backend translation of [lints.cxx]
        const auto lint_m = argo::manifest::parse_manifest(
            "[package]\nname = \"msvc-lints\"\nversion = \"0.1.0\"\n"
            "[lints.cxx]\n"
            "all = \"warn\"\n"
            "extra = \"warn\"\n"
            "pedantic = \"warn\"\n"
            "shadow = \"warn\"\n"
            "conversion = \"warn\"\n"
            "return-type = \"deny\"\n"
            "unused = \"warn\"\n"
            "4996 = \"allow\"\n"
            "C4267 = \"deny\"\n"
            "dangling = \"deny\"\n"
            "gnu-only-unknown = \"warn\"\n");
        ctx.expect(lint_m.has_value(),
                   "[lints.cxx] with numeric MSVC codes (4996, C4267) parses cleanly");
        if (lint_m) {
            const auto msvc_flags = argo::manifest::lints_to_cxx_flags(
                lint_m->lints, argo::manifest::LintBackend::Msvc);
            const auto has_msvc = [&msvc_flags](std::string_view f) {
                return std::ranges::find(msvc_flags, f) != msvc_flags.end();
            };
            ctx.expect(has_msvc("/W4"), "MSVC all/extra -> /W4");
            ctx.expect(std::ranges::count(msvc_flags, "/W4") == 1,
                       "MSVC /W4 deduplicated across all + extra");
            ctx.expect(!has_msvc("/WX"), "MSVC warn-only groups do not emit /WX");
            ctx.expect(has_msvc("/permissive-"), "MSVC pedantic -> /permissive-");
            ctx.expect(has_msvc("/w14456") && has_msvc("/w14457") && has_msvc("/w14458") &&
                           has_msvc("/w14459"),
                       "MSVC shadow warn -> /w14456..4459");
            ctx.expect(has_msvc("/w14242") && has_msvc("/w14244"),
                       "MSVC conversion warn -> /w14242 /w14244");
            ctx.expect(has_msvc("/we4715"), "MSVC return-type deny -> /we4715");
            ctx.expect(has_msvc("/w14100") && has_msvc("/w14189"),
                       "MSVC unused warn -> /w14100 /w14189");
            ctx.expect(has_msvc("/wd4996"), "MSVC numeric 4996 allow -> /wd4996");
            ctx.expect(has_msvc("/we4267"), "MSVC C4267 deny -> /we4267");
            ctx.expect(!has_msvc("/Wdangling") && !has_msvc("/Wgnu-only-unknown"),
                       "MSVC ignores unknown GNU-only lint names");
            ctx.expect(msvc_flags.back() == "/wd4996",
                       "MSVC /wd4996 allow emitted after /W4 and warn/deny flags");

            // GnuClang backend skips numeric MSVC codes cleanly
            const auto gnu_flags = argo::manifest::lints_to_cxx_flags(
                lint_m->lints, argo::manifest::LintBackend::GnuClang);
            const auto has_gnu = [&gnu_flags](std::string_view f) {
                return std::ranges::find(gnu_flags, f) != gnu_flags.end();
            };
            ctx.expect(has_gnu("-Wall") && has_gnu("-Werror=dangling"),
                       "GnuClang emits standard GNU flags");
            ctx.expect(!has_gnu("-Wno-4996") && !has_gnu("-Werror=C4267"),
                       "GnuClang skips numeric MSVC warning codes");
            // 1-arg overload matches explicit GnuClang
            ctx.expect(argo::manifest::lints_to_cxx_flags(lint_m->lints) == gnu_flags,
                       "1-arg lints_to_cxx_flags defaults to GnuClang");
        }

        // MSVC deny on `all` emits `/W4` + `/WX`, and `return-type = "warn"` -> `/w14715`,
        // numeric `4996 = "warn"` -> `/w14996`, `4996 = "deny"` -> `/we4996`
        {
            argo::manifest::LintsConfig lc;
            lc.cxx = {
                {"all", "deny"},
                {"return-type", "warn"},
                {"4996", "warn"},
                {"4100", "deny"},
            };
            const auto mf =
                argo::manifest::lints_to_cxx_flags(lc, argo::manifest::LintBackend::Msvc);
            ctx.expect(mf == std::vector<std::string>{"/W4", "/WX", "/we4100", "/w14996", "/w14715"},
                       "MSVC group deny + warn/deny numeric/named translation exact");
        }
    }

    return ctx.summary();
}
