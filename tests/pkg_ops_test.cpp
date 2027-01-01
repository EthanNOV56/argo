import std;
import argo.test;
import argo.fs;
import argo.manifest;
import argo.build.pkg_ops;

int main() {
    argo::test::Context ctx;

    auto tmp = argo::test::TempDir::create("pkg_ops");
    ctx.expect(tmp.has_value(), "TempDir created for pkg_ops_test");
    if (!tmp) {
        return ctx.summary();
    }

    const auto app_dir = tmp->path() / "my_app";
    const auto lib_dir = tmp->path() / "math_lib";
    ctx.expect(argo::fs::create_directories(app_dir).has_value(), "create app_dir");
    ctx.expect(argo::fs::create_directories(lib_dir).has_value(), "create lib_dir");

    ctx.expect(argo::fs::write_text_file(lib_dir / "Argo.toml", "[package]\n"
                                                                "name = \"math-lib\"\n"
                                                                "version = \"0.1.0\"\n")
                   .has_value(),
               "write math_lib Argo.toml");

    constexpr std::string_view kInitialManifest = "# Project manifest comment\n"
                                                  "[package]\n"
                                                  "name = \"my-app\" # keep inline comment\n"
                                                  "version = \"0.1.0\"\n"
                                                  "\n"
                                                  "[dependencies]\n"
                                                  "# Existing dep\n"
                                                  "core = \"^0.1\"\n";
    ctx.expect(argo::fs::write_text_file(app_dir / "Argo.toml", kInitialManifest).has_value(),
               "write my_app Argo.toml");

    // 1. `add --path ../math_lib` with auto-detected package name
    {
        argo::build::AddDepRequest req;
        req.path = std::filesystem::path("../math_lib");
        const auto res = argo::build::add_dependency_to_manifest(app_dir, req);
        ctx.expect(res.has_value(), "add --path auto-detects package name");
        if (res) {
            ctx.expect_eq(res->dep_key, std::string("math-lib"), "auto-detected dep key");
            ctx.expect_eq(res->section, std::string("dependencies"), "target section");
            ctx.expect(res->updated_toml.contains("# Project manifest comment"),
                       "preserves top comment");
            ctx.expect(res->updated_toml.contains("name = \"my-app\" # keep inline comment"),
                       "preserves inline comment");
            ctx.expect(res->updated_toml.contains("math-lib = { path = \"../math_lib\" }"),
                       "formatted path dep");
        }
    }

    // 2. `add net-mod --git https://example.com/net.git --tag v0.4.0`
    {
        argo::build::AddDepRequest req;
        req.spec = "net-mod";
        req.git = "https://example.com/net.git";
        req.tag = "v0.4.0";
        const auto res = argo::build::add_dependency_to_manifest(app_dir, req);
        ctx.expect(res.has_value(), "add --git --tag succeeds");
        if (res) {
            ctx.expect_eq(
                res->formatted_value,
                std::string("{ git = \"https://example.com/net.git\", tag = \"v0.4.0\" }"),
                "formatted git+tag dep");
        }
    }

    // 3. `add foo@^1.2 --dev` (creates [dev-dependencies])
    {
        argo::build::AddDepRequest req;
        req.spec = "foo@^1.2";
        req.dev = true;
        const auto res = argo::build::add_dependency_to_manifest(app_dir, req);
        ctx.expect(res.has_value(), "add foo@^1.2 --dev succeeds");
        if (res) {
            ctx.expect_eq(res->section, std::string("dev-dependencies"),
                          "dev-dependencies section");
            ctx.expect_eq(res->formatted_value, std::string("\"^1.2\""), "registry shorthand");
        }
    }

    // 4. `add real-math@~2.0.1 --registry my-reg --rename math-alias --build`
    {
        argo::build::AddDepRequest req;
        req.spec = "real-math@~2.0.1";
        req.registry = "my-reg";
        req.rename = "math-alias";
        req.build = true;
        const auto res = argo::build::add_dependency_to_manifest(app_dir, req);
        ctx.expect(res.has_value(), "add with --registry --rename --build succeeds");
        if (res) {
            ctx.expect_eq(res->dep_key, std::string("math-alias"), "renamed dep_key");
            ctx.expect_eq(res->section, std::string("build-dependencies"),
                          "build-dependencies section");
            ctx.expect(res->formatted_value.contains("package = \"real-math\"") &&
                           res->formatted_value.contains("registry = \"my-reg\""),
                       "includes package rename and registry");
        }
    }

    // 5. `--dry-run` does NOT modify file on disk
    {
        const auto before = argo::fs::read_text_file(app_dir / "Argo.toml");
        ctx.expect(before.has_value(), "read Argo.toml before dry-run");

        argo::build::AddDepRequest req;
        req.spec = "ephemeral";
        req.dry_run = true;
        const auto res = argo::build::add_dependency_to_manifest(app_dir, req, "^3.0");
        ctx.expect(res.has_value(), "dry-run add with default_registry_version succeeds");
        if (res) {
            ctx.expect(res->updated_toml.contains("ephemeral = \"^3.0\""),
                       "dry-run returns preview TOML");
        }
        const auto after = argo::fs::read_text_file(app_dir / "Argo.toml");
        ctx.expect(after.has_value() && before.has_value() && *after == *before,
                   "dry-run did not modify Argo.toml on disk");
    }

    // 6. Verify persisted Argo.toml parses cleanly via argo::manifest::load_manifest
    {
        const auto manifest = argo::manifest::load_manifest(app_dir);
        ctx.expect(manifest.has_value(), "persisted Argo.toml parses cleanly");
        if (manifest) {
            ctx.expect_eq(manifest->dependencies.size(), std::size_t{3}, "3 normal deps");
            ctx.expect_eq(manifest->dev_dependencies.size(), std::size_t{1}, "1 dev dep");
            ctx.expect_eq(manifest->build_dependencies.size(), std::size_t{1}, "1 build dep");
        }
    }

    // 7. `remove_dependencies_from_manifest` preserving comments & failing on missing dep
    {
        const std::vector<std::string> to_remove{"math-lib", "net-mod"};
        const auto rm = argo::build::remove_dependencies_from_manifest(app_dir, to_remove);
        ctx.expect(rm.has_value() && rm->size() == 2, "removed 2 normal deps");

        const auto text = argo::fs::read_text_file(app_dir / "Argo.toml");
        ctx.expect(text.has_value(), "read Argo.toml after remove");
        if (text) {
            ctx.expect(text->contains("# Project manifest comment") &&
                           text->contains("# Existing dep") && text->contains("core = \"^0.1\""),
                       "comments and remaining dep preserved after remove");
            ctx.expect(!text->contains("math-lib") && !text->contains("net-mod"),
                       "removed deps absent from file");
        }

        // Removing missing dep fails cleanly
        const std::vector<std::string> missing{"not-there"};
        ctx.expect(!argo::build::remove_dependencies_from_manifest(app_dir, missing).has_value(),
                   "removing missing dep fails");
    }

    // 8. Validation errors on conflicting flags
    {
        argo::build::AddDepRequest both_dev_build;
        both_dev_build.spec = "x@^1.0";
        both_dev_build.dev = true;
        both_dev_build.build = true;
        ctx.expect(!argo::build::add_dependency_to_manifest(app_dir, both_dev_build).has_value(),
                   "--dev + --build rejected");

        argo::build::AddDepRequest both_git_refs;
        both_git_refs.spec = "x";
        both_git_refs.git = "https://example.com/x.git";
        both_git_refs.tag = "v1";
        both_git_refs.branch = "main";
        ctx.expect(!argo::build::add_dependency_to_manifest(app_dir, both_git_refs).has_value(),
                   "--tag + --branch rejected");

        argo::build::AddDepRequest no_ver;
        no_ver.spec = "x";
        ctx.expect(!argo::build::add_dependency_to_manifest(app_dir, no_ver).has_value(),
                   "registry dep without version or default rejected");
    }

    // 9. GitHub / URL shorthands, bare Git/Path metadata, `--xrepo`, `--pkg-config`/`--sys`
    {
        // 9a. `owner/repo --tag v3.11.3` expands to GitHub URL and infers `json`
        argo::build::AddDepRequest gh_req;
        gh_req.spec = "nlohmann/json";
        gh_req.tag = "v3.11.3";
        const auto gh_res = argo::build::add_dependency_to_manifest(app_dir, gh_req);
        ctx.expect(gh_res.has_value(), "add nlohmann/json --tag v3.11.3 succeeds");
        if (gh_res) {
            ctx.expect_eq(gh_res->dep_key, std::string("json"), "inferred dep name 'json'");
            ctx.expect_eq(
                gh_res->formatted_value,
                std::string("{ git = \"https://github.com/nlohmann/json.git\", tag = \"v3.11.3\" }"),
                "expanded GitHub shorthand");
        }

        // 9b. `gh:fmtlib/fmt` with bare metadata (`include_dirs`, `sources`, `defines`)
        argo::build::AddDepRequest fmt_req;
        fmt_req.spec = "gh:fmtlib/fmt";
        fmt_req.tag = "11.1.4";
        fmt_req.include_dirs = {"include"};
        fmt_req.sources = {"src/format.cc", "src/os.cc"};
        fmt_req.defines = {"FMT_USE_EXCEPTIONS=1"};
        const auto fmt_res = argo::build::add_dependency_to_manifest(app_dir, fmt_req);
        ctx.expect(fmt_res.has_value(), "add gh:fmtlib/fmt with bare metadata succeeds");
        if (fmt_res) {
            ctx.expect_eq(fmt_res->dep_key, std::string("fmt"), "inferred dep name 'fmt'");
            ctx.expect(fmt_res->formatted_value.contains("include_dirs = [\"include\"]") &&
                           fmt_res->formatted_value.contains(
                               "sources = [\"src/format.cc\", \"src/os.cc\"]") &&
                           fmt_res->formatted_value.contains("defines = [\"FMT_USE_EXCEPTIONS=1\"]"),
                       "serialized bare metadata into inline table");
        }

        // 9c. Bare path dep without Argo.toml infers name from directory basename
        const auto vendor_dir = tmp->path() / "stb";
        ctx.expect(argo::fs::create_directories(vendor_dir).has_value(), "mkdir vendor stb");
        argo::build::AddDepRequest path_bare;
        path_bare.path = std::filesystem::path("../stb");
        path_bare.include_dirs = {"."};
        const auto path_res = argo::build::add_dependency_to_manifest(app_dir, path_bare);
        ctx.expect(path_res.has_value(), "bare --path with --include-dir infers basename");
        if (path_res) {
            ctx.expect_eq(path_res->dep_key, std::string("stb"), "inferred dep name 'stb'");
            ctx.expect(path_res->formatted_value.contains("include_dirs = [\".\"]"),
                       "path dep includes include_dirs");
        }

        // 9d. `--xrepo` and `xrepo:` shorthand + `remove --xrepo`
        argo::build::AddDepRequest x1;
        x1.spec = "zlib";
        x1.xrepo = true;
        const auto x1_res = argo::build::add_dependency_to_manifest(app_dir, x1);
        ctx.expect(x1_res.has_value() && x1_res->is_xrepo && x1_res->section == "build",
                   "add --xrepo zlib writes to [build].xrepo");

        argo::build::AddDepRequest x2;
        x2.spec = "xrepo:fmt 11.x";
        const auto x2_res = argo::build::add_dependency_to_manifest(app_dir, x2);
        ctx.expect(x2_res.has_value() && x2_res->is_xrepo, "add xrepo:fmt 11.x shorthand works");

        // 9e. `--pkg-config` and `sys:` shorthand + `remove --pkg-config`
        argo::build::AddDepRequest pc1;
        pc1.spec = "openssl";
        pc1.pkg_config = true;
        const auto pc1_res = argo::build::add_dependency_to_manifest(app_dir, pc1);
        ctx.expect(pc1_res.has_value() && pc1_res->is_pkg_config, "add --pkg-config openssl ok");

        argo::build::AddDepRequest pc2;
        pc2.spec = "sys:sqlite3";
        const auto pc2_res = argo::build::add_dependency_to_manifest(app_dir, pc2);
        ctx.expect(pc2_res.has_value() && pc2_res->is_pkg_config, "add sys:sqlite3 shorthand ok");

        const auto m_after = argo::manifest::load_manifest(app_dir);
        ctx.expect(m_after.has_value(), "manifest with bare git/path + xrepo + pkg_config parses");
        if (m_after) {
            ctx.expect(m_after->build.xrepo == std::vector<std::string>{"zlib", "fmt 11.x"},
                       "[build].xrepo has both packages");
            ctx.expect(m_after->build.pkg_config == std::vector<std::string>{"openssl", "sqlite3"},
                       "[build].pkg_config has both packages");
        }

        const std::vector<std::string> rm_xr{"zlib"};
        const auto rm_xr_res = argo::build::remove_dependencies_from_manifest(
            app_dir, rm_xr, false, false, false, /*xrepo=*/true, false);
        ctx.expect(rm_xr_res.has_value(), "remove --xrepo zlib succeeds");

        const std::vector<std::string> rm_pc{"openssl", "sqlite3"};
        const auto rm_pc_res = argo::build::remove_dependencies_from_manifest(
            app_dir, rm_pc, false, false, false, false, /*pkg_config=*/true);
        ctx.expect(rm_pc_res.has_value(), "remove --pkg-config openssl sqlite3 succeeds");

        const auto m_cleaned = argo::manifest::load_manifest(app_dir);
        ctx.expect(m_cleaned.has_value(), "manifest parses cleanly after xrepo/pkg_config remove");
        if (m_cleaned) {
            ctx.expect(m_cleaned->build.xrepo == std::vector<std::string>{"fmt 11.x"},
                       "remaining [build].xrepo entry preserved");
            ctx.expect(m_cleaned->build.pkg_config.empty(),
                       "empty [build].pkg_config removed cleanly");
        }
    }

    return ctx.summary();
}
