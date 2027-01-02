import std;
import argo.test;
import argo.fs;
import argo.process;
import argo.process.native;
import argo.manifest;
import argo.lockfile;
import argo.global_config;
import argo.registry;
import argo.sparse_registry;
import argo.features;
import argo.resolver;

namespace {

using argo::process::CommandSpec;
using argo::process::NativeProcessRunner;
using argo::registry::index_relative_path;
using argo::registry::pack_deterministic_tarball;
using argo::registry::publish_to_registry;
using argo::registry::RegistryDep;
using argo::registry::RegistrySourceKind;
using argo::registry::RegistryVersionRecord;
using argo::registry::serialize_index_lines;
using argo::resolver::resolve_multi_root_dependencies;
using argo::resolver::resolve_project_dependencies;
using argo::resolver::ResolveOptions;

void run_git_ok(const std::filesystem::path& dir, std::vector<std::string> args,
                NativeProcessRunner& runner) {
    CommandSpec cmd;
    cmd.args = std::move(args);
    cmd.working_dir = dir;
    cmd.capture_output = true;
    cmd.capture_stderr_separately = true;
    cmd.env_overrides = {
        {"GIT_AUTHOR_NAME", "Argo Test"},
        {"GIT_AUTHOR_EMAIL", "test@argo.local"},
        {"GIT_COMMITTER_NAME", "Argo Test"},
        {"GIT_COMMITTER_EMAIL", "test@argo.local"},
    };
    const auto res = runner.run(cmd);
    if (!res || res->exit_code != 0) {
        std::println(std::cerr, "git helper failed in '{}': {}", dir.string(),
                     res ? res->stderr_output : res.error());
        std::abort();
    }
}

[[nodiscard]] std::string git_head_sha(const std::filesystem::path& dir,
                                       NativeProcessRunner& runner) {
    CommandSpec cmd;
    cmd.args = {"git", "rev-parse", "HEAD"};
    cmd.working_dir = dir;
    cmd.capture_output = true;
    cmd.capture_stderr_separately = true;
    const auto res = runner.run(cmd);
    if (!res || res->exit_code != 0) {
        std::abort();
    }
    std::string sha = res->stdout_output;
    while (!sha.empty() && (sha.back() == '\n' || sha.back() == '\r')) {
        sha.pop_back();
    }
    return sha;
}

[[nodiscard]] std::size_t index_of_pkg(const argo::resolver::ResolvedGraph& g,
                                       std::string_view name) {
    for (std::size_t i = 0; i < g.packages.size(); ++i) {
        if (g.packages[i].name == name) {
            return i;
        }
    }
    return g.packages.size();
}

void write_pkg(const std::filesystem::path& dir, std::string_view toml,
               std::string_view src_code = "export module m;\n") {
    if (!argo::fs::create_directories(dir / "src").has_value()) {
        std::abort();
    }
    if (!argo::fs::write_text_file(dir / "Argo.toml", toml).has_value()) {
        std::abort();
    }
    if (!argo::fs::write_text_file(dir / "src" / "lib.cppm", src_code).has_value()) {
        std::abort();
    }
}

void test_path_git_registry_and_lockfile_state_machine(argo::test::Context& ctx) {
    const auto tmp = argo::test::TempDir::create("res-e2e");
    ctx.expect(tmp.has_value(), "created temp dir");
    if (!tmp) {
        return;
    }

    NativeProcessRunner runner;
    const auto cache_root = tmp->path() / "cache";

    // 1. Set up a local Git Index registry
    const auto reg_root = tmp->path() / "registry";
    const auto reg_index = reg_root / "index";
    const auto reg_pkgs = reg_root / "packages";
    ctx.expect(argo::fs::create_directories(reg_index).has_value(), "mkdir reg_index");
    ctx.expect(argo::fs::create_directories(reg_pkgs).has_value(), "mkdir reg_pkgs");
    run_git_ok(reg_index, {"git", "init", "-b", "main"}, runner);
    const std::string cfg =
        std::format("{{\"dl\":\"file://{}/{{crate}}-{{version}}.tar.gz\",\"api\":\"file://{}\"}}\n",
                    reg_pkgs.generic_string(), reg_root.generic_string());
    ctx.expect(argo::fs::write_text_file(reg_index / "config.json", cfg).has_value(),
               "write config.json");
    run_git_ok(reg_index, {"git", "add", "config.json"}, runner);
    run_git_ok(reg_index, {"git", "commit", "-m", "Init index"}, runner);

    // Publish reg-core 1.0.0 and reg-util 1.0.0 (depends on reg-core ^1.0.0)
    const auto reg_core_src = tmp->path() / "pub_reg_core_10";
    write_pkg(reg_core_src, "[package]\nname = \"reg-core\"\nversion = \"1.0.0\"\n");
    RegistryVersionRecord rc10;
    rc10.name = "reg-core";
    rc10.vers = "1.0.0";
    rc10.license = "MIT";
    ctx.expect(publish_to_registry(reg_core_src, rc10, reg_index, false, runner).has_value(),
               "publish reg-core 1.0.0");

    const auto reg_util_src = tmp->path() / "pub_reg_util_10";
    write_pkg(reg_util_src, "[package]\nname = \"reg-util\"\nversion = \"1.0.0\"\n"
                            "[dependencies]\nreg-core = \"^1.0.0\"\n");
    RegistryVersionRecord ru10;
    ru10.name = "reg-util";
    ru10.vers = "1.0.0";
    ru10.deps = {RegistryDep{"reg-core", "^1.0.0", "normal", ""}};
    ctx.expect(publish_to_registry(reg_util_src, ru10, reg_index, false, runner).has_value(),
               "publish reg-util 1.0.0");

    // 2. Set up a local Git dependency repo `git-helper` (commit 1)
    const auto git_dep_dir = tmp->path() / "git_helper_repo";
    write_pkg(git_dep_dir, "[package]\nname = \"git-helper\"\nversion = \"0.1.0\"\n",
              "export module git_helper; export int v() { return 1; }\n");
    run_git_ok(git_dep_dir, {"git", "init", "-b", "main"}, runner);
    run_git_ok(git_dep_dir, {"git", "add", "."}, runner);
    run_git_ok(git_dep_dir, {"git", "commit", "-m", "v0.1.0"}, runner);
    const std::string git_sha1 = git_head_sha(git_dep_dir, runner);

    // 3. Set up a local Path dependency `local-lib` (with a dev-dep that MUST NOT leak!)
    const auto local_dep_dir = tmp->path() / "local-lib";
    const auto leaked_dev_dir = tmp->path() / "leaked-dev";
    write_pkg(leaked_dev_dir, "[package]\nname = \"leaked-dev\"\nversion = \"0.1.0\"\n");
    write_pkg(local_dep_dir, "[package]\nname = \"local-lib\"\nversion = \"0.2.0\"\n"
                             "[dev-dependencies]\nleaked-dev = { path = \"../leaked-dev\" }\n");

    // 4. Set up root dev-dep and build-dep
    const auto root_dev_dir = tmp->path() / "root-dev";
    const auto root_build_dir = tmp->path() / "root-build";
    write_pkg(root_dev_dir, "[package]\nname = \"root-dev\"\nversion = \"0.1.0\"\n");
    write_pkg(root_build_dir, "[package]\nname = \"root-build\"\nversion = \"0.1.0\"\n");

    // 5. Create root app combining Path + Git + Registry + dev-dep + build-dep
    const auto app_dir = tmp->path() / "my-app";
    const std::string app_toml =
        std::format("[package]\nname = \"my-app\"\nversion = \"0.1.0\"\n\n"
                    "[dependencies]\n"
                    "local-lib = {{ path = \"../local-lib\" }}\n"
                    "git-helper = {{ git = \"{}\" }}\n"
                    "reg-util = \"^1.0.0\"\n\n"
                    "[dev-dependencies]\n"
                    "root-dev = {{ path = \"../root-dev\" }}\n\n"
                    "[build-dependencies]\n"
                    "root-build = {{ path = \"../root-build\" }}\n\n"
                    "[registries.local]\n"
                    "index = \"{}\"\n",
                    git_dep_dir.generic_string(), reg_index.generic_string());
    write_pkg(app_dir, app_toml);

    // A. `--locked` fails immediately when `Argo.lock` is missing (without creating it!)
    {
        ResolveOptions opts;
        opts.locked = true;
        opts.cache_root = cache_root;
        const auto res = resolve_project_dependencies(app_dir, opts, runner);
        ctx.expect(!res.has_value(), "--locked fails when Argo.lock is missing");
        ctx.expect(!argo::fs::exists(app_dir / "Argo.lock").value_or(true),
                   "--locked does not create Argo.lock");
    }

    // B. Normal resolution generates deterministic `Argo.lock` and topological order
    std::string lock_v1;
    {
        ResolveOptions opts;
        opts.include_dev = true;
        opts.include_build = true;
        opts.cache_root = cache_root;
        const auto res = resolve_project_dependencies(app_dir, opts, runner);
        ctx.expect(res.has_value(), "unified Path+Git+Registry resolution succeeds");
        if (res) {
            ctx.expect(res->lockfile_changed, "initial resolve writes Argo.lock");
            ctx.expect_eq(res->packages.size(), std::size_t{7},
                          "7 packages: reg-core, reg-util, git-helper, local-lib, root-dev, "
                          "root-build, my-app");
            ctx.expect(index_of_pkg(*res, "leaked-dev") == res->packages.size(),
                       "transitive [dev-dependencies] MUST NOT leak");
            ctx.expect(index_of_pkg(*res, "reg-core") < index_of_pkg(*res, "reg-util"),
                       "topo: reg-core precedes reg-util");
            ctx.expect(index_of_pkg(*res, "reg-util") < index_of_pkg(*res, "my-app"),
                       "topo: reg-util precedes my-app");
            ctx.expect(index_of_pkg(*res, "git-helper") < index_of_pkg(*res, "my-app"),
                       "topo: git-helper precedes my-app");
            ctx.expect(index_of_pkg(*res, "local-lib") < index_of_pkg(*res, "my-app"),
                       "topo: local-lib precedes my-app");
            ctx.expect(index_of_pkg(*res, "root-dev") < index_of_pkg(*res, "my-app"),
                       "topo: root-dev included when include_dev=true");
            ctx.expect(index_of_pkg(*res, "root-build") < index_of_pkg(*res, "my-app"),
                       "topo: root-build included when include_build=true");

            const auto raw_lock = argo::fs::read_text_file(app_dir / "Argo.lock");
            ctx.expect(raw_lock.has_value(), "Argo.lock persisted");
            if (raw_lock) {
                lock_v1 = *raw_lock;
                ctx.expect(lock_v1.contains("sha256:"), "Argo.lock records sha256 checksum");
                ctx.expect(lock_v1.contains(git_sha1), "Argo.lock pins exact Git commit SHA");
            }
        }
    }

    // C. Repeat resolve is byte-identical (`lockfile_changed == false`) & passes
    // `--locked`/`--frozen`
    {
        ResolveOptions opts;
        opts.include_dev = true;
        opts.include_build = true;
        opts.frozen = true; // implies locked + offline!
        opts.cache_root = cache_root;
        const auto res = resolve_project_dependencies(app_dir, opts, runner);
        ctx.expect(res.has_value(), "--frozen succeeds offline from warm cache");
        if (res) {
            ctx.expect(!res->lockfile_changed, "repeat resolve has zero lockfile diff");
        }
    }

    // D. `--frozen` fails offline on a cold cache
    {
        ResolveOptions opts;
        opts.include_dev = true;
        opts.include_build = true;
        opts.frozen = true;
        opts.cache_root = tmp->path() / "cold_cache";
        const auto res = resolve_project_dependencies(app_dir, opts, runner);
        ctx.expect(!res.has_value(), "--frozen fails offline on cold cache");
    }

    // E. Publish newer reg-core 1.2.0 and advance git-helper to commit 2:
    //    - Normal resolve MUST preserve pinned versions from Argo.lock!
    //    - `force_update` (`argo update`) advances to 1.2.0 and commit 2!
    //    - `force_update` + `-p reg-core --precise 1.0.0` pins back to 1.0.0!
    const auto reg_core_12_src = tmp->path() / "pub_reg_core_12";
    write_pkg(reg_core_12_src, "[package]\nname = \"reg-core\"\nversion = \"1.2.0\"\n");
    RegistryVersionRecord rc12 = rc10;
    rc12.vers = "1.2.0";
    ctx.expect(publish_to_registry(reg_core_12_src, rc12, reg_index, false, runner).has_value(),
               "publish reg-core 1.2.0");

    ctx.expect(argo::fs::write_text_file(git_dep_dir / "src" / "lib.cppm",
                                         "export module git_helper; export int v() { return 2; }\n")
                   .has_value(),
               "update git-helper");
    run_git_ok(git_dep_dir, {"git", "add", "."}, runner);
    run_git_ok(git_dep_dir, {"git", "commit", "-m", "v0.1.0-next"}, runner);
    const std::string git_sha2 = git_head_sha(git_dep_dir, runner);

    // Normal resolve keeps locked reg-core 1.0.0 and git_sha1!
    {
        ResolveOptions opts;
        opts.include_dev = true;
        opts.include_build = true;
        opts.cache_root = cache_root;
        const auto res = resolve_project_dependencies(app_dir, opts, runner);
        ctx.expect(res.has_value(), "normal resolve preserves lock");
        if (res) {
            const auto& rc = res->packages[index_of_pkg(*res, "reg-core")];
            const auto& gh = res->packages[index_of_pkg(*res, "git-helper")];
            ctx.expect_eq(rc.version, std::string("1.0.0"), "lock preserved reg-core 1.0.0");
            ctx.expect(gh.source.contains(git_sha1), "lock preserved git_sha1");
            ctx.expect(!res->lockfile_changed, "lockfile unchanged");
        }
    }

    // `force_update` with `--locked` MUST fail
    {
        ResolveOptions opts;
        opts.force_update = true;
        opts.locked = true;
        opts.cache_root = cache_root;
        ctx.expect(!resolve_project_dependencies(app_dir, opts, runner).has_value(),
                   "force_update rejected under --locked");
    }

    // `force_update` advances reg-core -> 1.2.0 and git-helper -> git_sha2!
    {
        ResolveOptions opts;
        opts.include_dev = true;
        opts.include_build = true;
        opts.force_update = true;
        opts.cache_root = cache_root;
        const auto res = resolve_project_dependencies(app_dir, opts, runner);
        ctx.expect(res.has_value(), "argo update advances registry & git deps");
        if (res) {
            const auto& rc = res->packages[index_of_pkg(*res, "reg-core")];
            const auto& gh = res->packages[index_of_pkg(*res, "git-helper")];
            ctx.expect_eq(rc.version, std::string("1.2.0"), "updated reg-core to 1.2.0");
            ctx.expect(gh.source.contains(git_sha2), "updated git-helper to git_sha2");
            ctx.expect(res->lockfile_changed, "update rewrote Argo.lock");
        }
    }

    // `force_update` with `-p reg-core --precise 1.0.0` pins reg-core back to 1.0.0 while keeping
    // git_sha2!
    {
        ResolveOptions opts;
        opts.include_dev = true;
        opts.include_build = true;
        opts.force_update = true;
        opts.update_package = "reg-core";
        opts.precise_version = "1.0.0";
        opts.cache_root = cache_root;
        const auto res = resolve_project_dependencies(app_dir, opts, runner);
        ctx.expect(res.has_value(), "argo update -p reg-core --precise 1.0.0 succeeds");
        if (res) {
            const auto& rc = res->packages[index_of_pkg(*res, "reg-core")];
            const auto& gh = res->packages[index_of_pkg(*res, "git-helper")];
            ctx.expect_eq(rc.version, std::string("1.0.0"), "precise pinned reg-core to 1.0.0");
            ctx.expect(gh.source.contains(git_sha2), "untouched git-helper stayed at git_sha2");
        }
    }

    // F. Modify Argo.toml so Argo.lock drifts -> `--locked` fails WITHOUT mutating Argo.lock!
    {
        const auto lock_before = argo::fs::read_text_file(app_dir / "Argo.lock");
        const auto extra_dir = tmp->path() / "extra-lib";
        write_pkg(extra_dir, "[package]\nname = \"extra-lib\"\nversion = \"0.1.0\"\n");

        const std::string drifted_toml = app_toml + "\n# drift\n";
        // Add extra-lib to [dependencies]
        const auto pos = drifted_toml.find("[dependencies]\n");
        std::string updated_toml = drifted_toml;
        updated_toml.insert(pos + std::string("[dependencies]\n").size(),
                            "extra-lib = { path = \"../extra-lib\" }\n");
        ctx.expect(argo::fs::write_text_file(app_dir / "Argo.toml", updated_toml).has_value(),
                   "drift Argo.toml");

        ResolveOptions opts;
        opts.include_dev = true;
        opts.include_build = true;
        opts.locked = true;
        opts.cache_root = cache_root;
        const auto res = resolve_project_dependencies(app_dir, opts, runner);
        ctx.expect(!res.has_value(), "--locked fails when Argo.toml drifts");

        const auto lock_after = argo::fs::read_text_file(app_dir / "Argo.lock");
        ctx.expect(lock_before.has_value() && lock_after.has_value() && *lock_before == *lock_after,
                   "--locked did NOT mutate Argo.lock on failure");
    }
}

void test_multi_root_workspace_and_cycle_detection(argo::test::Context& ctx) {
    const auto tmp = argo::test::TempDir::create("res-ws");
    ctx.expect(tmp.has_value(), "created temp dir");
    if (!tmp) {
        return;
    }

    NativeProcessRunner runner;

    // 1. Multi-root workspace sharing one Argo.lock and common path dep
    {
        const auto ws_dir = tmp->path() / "ws";
        ctx.expect(argo::fs::create_directories(ws_dir).has_value(), "mkdir ws");
        ctx.expect(argo::fs::write_text_file(
                       ws_dir / "Argo.toml",
                       "[workspace]\nmembers = [\"crates/*\"]\n"
                       "[workspace.package]\nversion = \"0.5.0\"\nedition = \"23\"\n"
                       "[workspace.dependencies]\nshared = { path = \"crates/shared\" }\n")
                       .has_value(),
                   "write ws root Argo.toml");

        write_pkg(ws_dir / "crates" / "shared",
                  "[package]\nname = \"shared\"\nversion = { workspace = true }\n"
                  "edition = { workspace = true }\n");
        write_pkg(ws_dir / "crates" / "alpha",
                  "[package]\nname = \"alpha\"\nversion = { workspace = true }\n"
                  "[dependencies]\nshared = { workspace = true }\n");
        write_pkg(ws_dir / "crates" / "beta",
                  "[package]\nname = \"beta\"\nversion = { workspace = true }\n"
                  "[dependencies]\nshared = { workspace = true }\n");

        const std::vector<std::filesystem::path> roots = {
            ws_dir / "crates" / "alpha",
            ws_dir / "crates" / "beta",
        };
        ResolveOptions opts;
        opts.lockfile_dir = ws_dir;
        opts.cache_root = tmp->path() / "cache";

        const auto res = resolve_multi_root_dependencies(roots, opts, runner);
        ctx.expect(res.has_value(), "multi-root workspace resolves cleanly");
        if (res) {
            ctx.expect_eq(res->packages.size(), std::size_t{3}, "shared + alpha + beta");
            ctx.expect(index_of_pkg(*res, "shared") < index_of_pkg(*res, "alpha"),
                       "shared precedes alpha");
            ctx.expect(index_of_pkg(*res, "shared") < index_of_pkg(*res, "beta"),
                       "shared precedes beta");
            ctx.expect(argo::fs::exists(ws_dir / "Argo.lock").value_or(false),
                       "single unified Argo.lock written at workspace root");
        }
    }

    // 2. Package dependency cycle rejected via argo.graph::topo_sort
    {
        const auto cyc_root = tmp->path() / "cycle";
        write_pkg(cyc_root / "a", "[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                                  "[dependencies]\nb = { path = \"../b\" }\n");
        write_pkg(cyc_root / "b", "[package]\nname = \"b\"\nversion = \"0.1.0\"\n"
                                  "[dependencies]\na = { path = \"../a\" }\n");

        ResolveOptions opts;
        opts.write_lockfile = false;
        const auto res = resolve_project_dependencies(cyc_root / "a", opts, runner);
        ctx.expect(!res.has_value(), "cyclic path dependencies rejected");
        if (!res) {
            ctx.expect(res.error().contains("cycle"), "error mentions cycle");
        }
    }
}

void test_sparse_file_registry_lockfile_and_update(argo::test::Context& ctx) {
    const auto tmp = argo::test::TempDir::create("res-sparse");
    ctx.expect(tmp.has_value(), "created temp dir");
    if (!tmp) {
        return;
    }

    NativeProcessRunner runner;
    const auto cache_root = tmp->path() / "cache";
    const auto sparse_index = tmp->path() / "sparse_index";
    const auto tarballs = tmp->path() / "tarballs";
    ctx.expect(argo::fs::create_directories(sparse_index).has_value(), "mkdir sparse_index");
    ctx.expect(argo::fs::create_directories(tarballs).has_value(), "mkdir tarballs");

    const auto pack_ver = [&tmp, &tarballs, &runner, &ctx](std::string_view name,
                                                           std::string_view vers,
                                                           std::string_view toml) -> std::string {
        const auto src_dir = tmp->path() / "pkg_src" / std::format("{}-{}", name, vers);
        write_pkg(src_dir, toml);
        const auto out = tarballs / std::format("{}-{}.tar.gz", name, vers);
        const auto packed = pack_deterministic_tarball(src_dir, name, vers, out, runner);
        ctx.expect(packed.has_value(), "pack sparse tarball");
        return packed ? packed->sha256_hex : std::string{};
    };

    const std::string sha_core_10 =
        pack_ver("sp-core", "1.0.0", "[package]\nname = \"sp-core\"\nversion = \"1.0.0\"\n");
    const std::string sha_core_11 =
        pack_ver("sp-core", "1.1.0", "[package]\nname = \"sp-core\"\nversion = \"1.1.0\"\n");
    const std::string sha_core_12 =
        pack_ver("sp-core", "1.2.0", "[package]\nname = \"sp-core\"\nversion = \"1.2.0\"\n");
    const std::string sha_util_20 = pack_ver("sp-util", "2.0.0",
                                             "[package]\nname = \"sp-util\"\nversion = \"2.0.0\"\n"
                                             "[dependencies]\nsp-core = \"^1.0.0\"\n");

    // Write sparse index config.json + sharded JSON Lines (NO git init!).
    const std::string cfg = std::format(
        R"({{"dl":"file://{}/{{crate}}-{{version}}.tar.gz","api":""}})", tarballs.generic_string());
    ctx.expect(argo::fs::write_text_file(sparse_index / "config.json", cfg).has_value(),
               "write sparse config.json");

    std::vector<RegistryVersionRecord> core_recs = {
        RegistryVersionRecord{"sp-core",
                              "1.0.0",
                              "Sparse core",
                              "MIT",
                              sha_core_10,
                              "",
                              "",
                              RegistrySourceKind::Tarball,
                              {},
                              false},
        RegistryVersionRecord{"sp-core",
                              "1.1.0",
                              "Sparse core",
                              "MIT",
                              sha_core_11,
                              "",
                              "",
                              RegistrySourceKind::Tarball,
                              {},
                              false},
        RegistryVersionRecord{"sp-core",
                              "1.2.0",
                              "Yanked core",
                              "MIT",
                              sha_core_12,
                              "",
                              "",
                              RegistrySourceKind::Tarball,
                              {},
                              true},
    };
    const std::vector<RegistryVersionRecord> util_recs = {
        RegistryVersionRecord{"sp-util",
                              "2.0.0",
                              "Sparse util",
                              "MIT",
                              sha_util_20,
                              "",
                              "",
                              RegistrySourceKind::Tarball,
                              {RegistryDep{"sp-core", "^1.0.0", "normal", ""}},
                              false},
    };

    const auto core_rel = index_relative_path("sp-core");
    const auto util_rel = index_relative_path("sp-util");
    ctx.expect(core_rel.has_value() && util_rel.has_value(), "sharded paths valid");
    ctx.expect(argo::fs::create_directories((sparse_index / *core_rel).parent_path()).has_value(),
               "mkdir sp-core shard");
    ctx.expect(argo::fs::create_directories((sparse_index / *util_rel).parent_path()).has_value(),
               "mkdir sp-util shard");
    ctx.expect(argo::fs::write_text_file(sparse_index / *core_rel, serialize_index_lines(core_recs))
                   .has_value(),
               "write sp-core shard");
    ctx.expect(argo::fs::write_text_file(sparse_index / *util_rel, serialize_index_lines(util_recs))
                   .has_value(),
               "write sp-util shard");

    const std::string sparse_url = "sparse+file://" + sparse_index.generic_string();
    const auto app_dir = tmp->path() / "sparse-app";
    write_pkg(app_dir, std::format("[package]\nname = \"sparse-app\"\nversion = \"0.1.0\"\n\n"
                                   "[dependencies]\nsp-util = \"^2.0.0\"\n\n"
                                   "[registries.local-sparse]\nindex = \"{}\"\n",
                                   sparse_url));

    // 1. Initial resolve via sparse+file:// writes Argo.lock with `source = "sparse+file://.../"`
    {
        ResolveOptions opts;
        opts.cache_root = cache_root;
        const auto res = resolve_project_dependencies(app_dir, opts, runner);
        ctx.expect(res.has_value(), "sparse+file:// resolution succeeds");
        if (res) {
            ctx.expect(res->lockfile_changed, "initial sparse resolve writes Argo.lock");
            ctx.expect_eq(res->packages.size(), std::size_t{3}, "sp-core, sp-util, sparse-app");
            ctx.expect(index_of_pkg(*res, "sp-core") < index_of_pkg(*res, "sp-util"),
                       "topo: sp-core precedes sp-util");
            ctx.expect(index_of_pkg(*res, "sp-util") < index_of_pkg(*res, "sparse-app"),
                       "topo: sp-util precedes sparse-app");
            const auto& core_pkg = res->packages[index_of_pkg(*res, "sp-core")];
            ctx.expect_eq(core_pkg.version, std::string("1.1.0"),
                          "resolved sp-core 1.1.0 (skipped yanked 1.2.0)");
            ctx.expect(core_pkg.source == (sparse_url + "/"),
                       "sparse package records normalized sparse+ source");
            ctx.expect_eq(core_pkg.checksum, "sha256:" + sha_core_11,
                          "sparse package records sha256 checksum");
        }
    }

    // 2. `--locked` round-trip is byte-identical
    {
        ResolveOptions opts;
        opts.locked = true;
        opts.cache_root = cache_root;
        const auto res = resolve_project_dependencies(app_dir, opts, runner);
        ctx.expect(res.has_value(), "--locked succeeds for sparse registry");
        if (res) {
            ctx.expect(!res->lockfile_changed, "--locked has zero lockfile diff");
        }
    }

    // 3. `--frozen` offline reuse from warm cache succeeds byte-identically
    {
        ResolveOptions opts;
        opts.frozen = true;
        opts.cache_root = cache_root;
        const auto res = resolve_project_dependencies(app_dir, opts, runner);
        ctx.expect(res.has_value(), "--frozen succeeds offline for sparse registry");
        if (res) {
            ctx.expect(!res->lockfile_changed, "--frozen has zero lockfile diff");
        }
    }

    // 4. Publish sp-core 1.3.0 to sparse index:
    //    - normal resolve preserves locked 1.1.0
    //    - force_update advances to 1.3.0
    //    - force_update + -p sp-core --precise 1.0.0 pins to 1.0.0
    const std::string sha_core_13 =
        pack_ver("sp-core", "1.3.0", "[package]\nname = \"sp-core\"\nversion = \"1.3.0\"\n");
    core_recs.push_back(RegistryVersionRecord{"sp-core",
                                              "1.3.0",
                                              "Sparse core 1.3",
                                              "MIT",
                                              sha_core_13,
                                              "",
                                              "",
                                              RegistrySourceKind::Tarball,
                                              {},
                                              false});
    ctx.expect(argo::fs::write_text_file(sparse_index / *core_rel, serialize_index_lines(core_recs))
                   .has_value(),
               "publish sp-core 1.3.0 to sparse index");

    {
        ResolveOptions opts;
        opts.cache_root = cache_root;
        const auto res = resolve_project_dependencies(app_dir, opts, runner);
        ctx.expect(res.has_value(), "normal sparse resolve keeps locked version");
        if (res) {
            ctx.expect_eq(res->packages[index_of_pkg(*res, "sp-core")].version,
                          std::string("1.1.0"), "locked sp-core stayed at 1.1.0");
            ctx.expect(!res->lockfile_changed, "lockfile unchanged");
        }
    }

    {
        ResolveOptions opts;
        opts.force_update = true;
        opts.cache_root = cache_root;
        const auto res = resolve_project_dependencies(app_dir, opts, runner);
        ctx.expect(res.has_value(), "sparse force_update advances to 1.3.0");
        if (res) {
            ctx.expect_eq(res->packages[index_of_pkg(*res, "sp-core")].version,
                          std::string("1.3.0"), "updated sp-core to 1.3.0");
            ctx.expect(res->lockfile_changed, "update rewrote Argo.lock");
        }
    }

    {
        ResolveOptions opts;
        opts.force_update = true;
        opts.update_package = "sp-core";
        opts.precise_version = "1.0.0";
        opts.cache_root = cache_root;
        const auto res = resolve_project_dependencies(app_dir, opts, runner);
        ctx.expect(res.has_value(), "sparse --precise 1.0.0 succeeds");
        if (res) {
            ctx.expect_eq(res->packages[index_of_pkg(*res, "sp-core")].version,
                          std::string("1.0.0"), "precise pinned sp-core to 1.0.0");
        }
    }
}

void test_features_activation_and_optional_dep_gating(argo::test::Context& ctx) {
    const auto tmp = argo::test::TempDir::create("res-features");
    ctx.expect(tmp.has_value(), "created temp dir");
    if (!tmp) {
        return;
    }

    NativeProcessRunner runner;
    const auto cache_root = tmp->path() / "cache";

    // Build a multi-package feature graph:
    //   feat-app -> mid (non-optional)
    //            -> opt-json (optional, enabled by default -> json -> dep:opt-json)
    //            -> opt-tls  (optional, enabled by tls -> dep:opt-tls, mid/tls)
    //            -> ghost-opt (optional, points to NON-EXISTENT dir; proves inactive optional
    //                          deps are NEVER loaded!)
    //   mid      -> mid-crypto (optional, enabled by mid's `tls` feature)
    //   opt-tls  has `verbose` feature activated weakly by feat-app's `weak-extra =
    //   ["opt-tls?/verbose"]`
    write_pkg(tmp->path() / "opt-json", "[package]\nname = \"opt-json\"\nversion = \"0.1.0\"\n");
    write_pkg(tmp->path() / "opt-tls", "[package]\nname = \"opt-tls\"\nversion = \"0.1.0\"\n"
                                       "[features]\nverbose = []\n");
    write_pkg(tmp->path() / "mid-crypto",
              "[package]\nname = \"mid-crypto\"\nversion = \"0.1.0\"\n");
    write_pkg(tmp->path() / "mid",
              "[package]\nname = \"mid\"\nversion = \"0.1.0\"\n"
              "[features]\ntls = [\"dep:mid-crypto\"]\n"
              "[dependencies]\nmid-crypto = { path = \"../mid-crypto\", optional = true }\n");

    // Also include an optional sparse registry dependency `opt-reg`.
    const auto sparse_index = tmp->path() / "sparse_index";
    const auto tarballs = tmp->path() / "tarballs";
    ctx.expect(argo::fs::create_directories(sparse_index).has_value(), "mkdir sparse_index");
    ctx.expect(argo::fs::create_directories(tarballs).has_value(), "mkdir tarballs");
    const auto opt_reg_src = tmp->path() / "opt_reg_src";
    write_pkg(opt_reg_src, "[package]\nname = \"opt-reg\"\nversion = \"0.3.0\"\n");
    const auto packed = pack_deterministic_tarball(opt_reg_src, "opt-reg", "0.3.0",
                                                   tarballs / "opt-reg-0.3.0.tar.gz", runner);
    ctx.expect(packed.has_value(), "pack opt-reg tarball");
    ctx.expect(argo::fs::write_text_file(
                   sparse_index / "config.json",
                   std::format(R"({{"dl":"file://{}/{{crate}}-{{version}}.tar.gz","api":""}})",
                               tarballs.generic_string()))
                   .has_value(),
               "write sparse config");
    const auto opt_reg_rel = index_relative_path("opt-reg");
    ctx.expect(opt_reg_rel.has_value(), "opt-reg rel path");
    ctx.expect(
        argo::fs::create_directories((sparse_index / *opt_reg_rel).parent_path()).has_value(),
        "mkdir opt-reg shard");
    const RegistryVersionRecord opt_reg_rec{
        "opt-reg", "0.3.0", "Optional sparse dep",       "MIT", packed ? packed->sha256_hex : "",
        "",        "",      RegistrySourceKind::Tarball, {},    false};
    ctx.expect(argo::fs::write_text_file(sparse_index / *opt_reg_rel,
                                         serialize_index_lines(std::span{&opt_reg_rec, 1}))
                   .has_value(),
               "write opt-reg shard");

    const auto app_dir = tmp->path() / "feat-app";
    write_pkg(app_dir,
              std::format("[package]\nname = \"feat-app\"\nversion = \"0.1.0\"\n\n"
                          "[features]\n"
                          "default = [\"json\"]\n"
                          "json = [\"dep:opt-json\"]\n"
                          "tls = [\"dep:opt-tls\", \"mid/tls\"]\n"
                          "weak-extra = [\"opt-tls?/verbose\"]\n"
                          "use-reg = [\"dep:opt-reg\"]\n"
                          "ghost = [\"dep:ghost-opt\"]\n\n"
                          "[dependencies]\n"
                          "mid = {{ path = \"../mid\" }}\n"
                          "opt-json = {{ path = \"../opt-json\", optional = true }}\n"
                          "opt-tls = {{ path = \"../opt-tls\", optional = true }}\n"
                          "opt-reg = {{ version = \"^0.3.0\", optional = true }}\n"
                          "ghost-opt = {{ path = \"../DOES_NOT_EXIST\", optional = true }}\n\n"
                          "[registries.sp]\nindex = \"sparse+file://{}/\"\n",
                          sparse_index.generic_string()));

    // 1. Default features: `default` + `json` -> `opt-json` resolved; `opt-tls`, `mid-crypto`,
    //    `opt-reg`, and `ghost-opt` are ALL skipped!
    {
        ResolveOptions opts;
        opts.write_lockfile = false;
        opts.cache_root = cache_root;
        const auto res = resolve_project_dependencies(app_dir, opts, runner);
        ctx.expect(res.has_value(), "default features resolve cleanly (inactive optional skipped)");
        if (res) {
            ctx.expect_eq(res->packages.size(), std::size_t{3}, "mid, opt-json, feat-app");
            ctx.expect(index_of_pkg(*res, "opt-json") < res->packages.size(), "opt-json enabled");
            ctx.expect(index_of_pkg(*res, "opt-tls") == res->packages.size(), "opt-tls skipped");
            ctx.expect(index_of_pkg(*res, "mid-crypto") == res->packages.size(),
                       "mid-crypto skipped");
            ctx.expect(index_of_pkg(*res, "opt-reg") == res->packages.size(), "opt-reg skipped");
            ctx.expect(index_of_pkg(*res, "ghost-opt") == res->packages.size(),
                       "ghost-opt skipped");

            const auto& defs = res->features.per_pkg_defines.at("feat-app");
            ctx.expect(std::ranges::find(defs, "ARGO_FEATURE_DEFAULT=1") != defs.end(),
                       "ARGO_FEATURE_DEFAULT=1 emitted");
            ctx.expect(std::ranges::find(defs, "ARGO_FEATURE_JSON=1") != defs.end(),
                       "ARGO_FEATURE_JSON=1 emitted");
            ctx.expect(std::ranges::find(defs, "ARGO_FEATURE_TLS=1") == defs.end(),
                       "ARGO_FEATURE_TLS=1 NOT emitted");
        }
    }

    // 2. `--no-default-features`: ALL optional deps skipped, zero defines on feat-app
    {
        ResolveOptions opts;
        opts.write_lockfile = false;
        opts.cache_root = cache_root;
        opts.feature_selection.no_default_features = true;
        const auto res = resolve_project_dependencies(app_dir, opts, runner);
        ctx.expect(res.has_value(), "--no-default-features resolves cleanly");
        if (res) {
            ctx.expect_eq(res->packages.size(), std::size_t{2}, "only mid + feat-app");
            ctx.expect(res->features.per_pkg_enabled.at("feat-app").empty(),
                       "no features enabled on feat-app");
            ctx.expect(res->features.per_pkg_defines.at("feat-app").empty(),
                       "no defines emitted for feat-app");
        }
    }

    // 3. `--no-default-features --features tls,weak-extra,use-reg`:
    //    - `opt-json` skipped
    //    - `opt-tls` enabled + weak `opt-tls?/verbose` activates `ARGO_FEATURE_VERBOSE=1`!
    //    - `mid/tls` activates `ARGO_FEATURE_TLS=1` on `mid` AND resolves `mid-crypto`!
    //    - `use-reg` activates & fetches optional sparse registry dep `opt-reg 0.3.0`!
    {
        ResolveOptions opts;
        opts.write_lockfile = false;
        opts.cache_root = cache_root;
        opts.feature_selection.no_default_features = true;
        opts.feature_selection.requested_features = {"tls", "weak-extra", "use-reg"};
        const auto res = resolve_project_dependencies(app_dir, opts, runner);
        ctx.expect(res.has_value(), "explicit features + dep/feat + weak + sparse opt succeeds");
        if (res) {
            ctx.expect_eq(res->packages.size(), std::size_t{5},
                          "mid-crypto, mid, opt-tls, opt-reg, feat-app");
            ctx.expect(index_of_pkg(*res, "opt-json") == res->packages.size(), "opt-json skipped");
            ctx.expect(index_of_pkg(*res, "opt-tls") < res->packages.size(), "opt-tls resolved");
            ctx.expect(index_of_pkg(*res, "mid-crypto") < index_of_pkg(*res, "mid"),
                       "topo: mid-crypto precedes mid");
            ctx.expect(index_of_pkg(*res, "opt-reg") < index_of_pkg(*res, "feat-app"),
                       "topo: opt-reg precedes feat-app");

            const auto& mid_defs = res->features.per_pkg_defines.at("mid");
            ctx.expect(std::ranges::find(mid_defs, "ARGO_FEATURE_TLS=1") != mid_defs.end(),
                       "mid receives ARGO_FEATURE_TLS=1");
            const auto& tls_defs = res->features.per_pkg_defines.at("opt-tls");
            ctx.expect(std::ranges::find(tls_defs, "ARGO_FEATURE_VERBOSE=1") != tls_defs.end(),
                       "opt-tls receives ARGO_FEATURE_VERBOSE=1 via weak feature");
        }
    }

    // 4. `--all-features` on a package where all optional deps exist activates everything
    {
        const auto all_dir = tmp->path() / "all-feat-app";
        write_pkg(all_dir, "[package]\nname = \"all-feat-app\"\nversion = \"0.1.0\"\n\n"
                           "[features]\n"
                           "a = [\"dep:opt-json\"]\n"
                           "b = [\"mid/tls\"]\n\n"
                           "[dependencies]\n"
                           "mid = { path = \"../mid\" }\n"
                           "opt-json = { path = \"../opt-json\", optional = true }\n"
                           "opt-tls = { path = \"../opt-tls\", optional = true }\n");

        ResolveOptions opts;
        opts.write_lockfile = false;
        opts.cache_root = cache_root;
        opts.feature_selection.all_features = true;
        const auto res = resolve_project_dependencies(all_dir, opts, runner);
        ctx.expect(res.has_value(), "--all-features resolves all declared & implicit opt deps");
        if (res) {
            ctx.expect_eq(res->packages.size(), std::size_t{5},
                          "mid-crypto, mid, opt-json, opt-tls, all-feat-app");
            ctx.expect(res->features.per_pkg_enabled.at("all-feat-app").contains("opt-tls"),
                       "implicit optional dep feature 'opt-tls' enabled by --all-features");
        }
    }

    // 5. Unknown requested feature fails fast
    {
        ResolveOptions opts;
        opts.write_lockfile = false;
        opts.cache_root = cache_root;
        opts.feature_selection.requested_features = {"does-not-exist"};
        const auto res = resolve_project_dependencies(app_dir, opts, runner);
        ctx.expect(!res.has_value() && res.error().contains("unknown feature"),
                   "unknown feature fails fast with clear error");
    }
}

void test_registry_prerelease_gating_end_to_end(argo::test::Context& ctx) {
    const auto tmp = argo::test::TempDir::create("res-prerelease");
    ctx.expect(tmp.has_value(), "created temp dir");
    if (!tmp) {
        return;
    }

    NativeProcessRunner runner;
    const auto cache_root = tmp->path() / "cache";

    // Prepare package sources shared by both Git-Index and Sparse registries:
    //   pre-lib: 1.2.3 and 1.3.0-alpha
    //   pre-mid: 1.0.0 -> pre-lib ^1.2.3
    //   pre-only: 1.3.0-alpha (only prerelease available)
    const auto lib_123_src = tmp->path() / "src_pre_lib_123";
    const auto lib_130a_src = tmp->path() / "src_pre_lib_130a";
    const auto mid_100_src = tmp->path() / "src_pre_mid_100";
    const auto only_130a_src = tmp->path() / "src_pre_only_130a";
    write_pkg(lib_123_src, "[package]\nname = \"pre-lib\"\nversion = \"1.2.3\"\n");
    write_pkg(lib_130a_src, "[package]\nname = \"pre-lib\"\nversion = \"1.3.0-alpha\"\n");
    write_pkg(mid_100_src, "[package]\nname = \"pre-mid\"\nversion = \"1.0.0\"\n"
                           "[dependencies]\npre-lib = \"^1.2.3\"\n");
    write_pkg(only_130a_src, "[package]\nname = \"pre-only\"\nversion = \"1.3.0-alpha\"\n");

    // 1. Classic Git-Index Registry
    const auto git_reg_root = tmp->path() / "git_reg";
    const auto git_index = git_reg_root / "index";
    const auto git_pkgs = git_reg_root / "packages";
    ctx.expect(argo::fs::create_directories(git_index).has_value(), "mkdir git_index");
    ctx.expect(argo::fs::create_directories(git_pkgs).has_value(), "mkdir git_pkgs");
    run_git_ok(git_index, {"git", "init", "-b", "main"}, runner);
    ctx.expect(
        argo::fs::write_text_file(
            git_index / "config.json",
            std::format("{{\"dl\":\"file://{}/{{crate}}-{{version}}.tar.gz\",\"api\":\"\"}}\n",
                        git_pkgs.generic_string()))
            .has_value(),
        "write git config.json");
    run_git_ok(git_index, {"git", "add", "config.json"}, runner);
    run_git_ok(git_index, {"git", "commit", "-m", "Init index"}, runner);

    RegistryVersionRecord rec_lib_123;
    rec_lib_123.name = "pre-lib";
    rec_lib_123.vers = "1.2.3";
    ctx.expect(publish_to_registry(lib_123_src, rec_lib_123, git_index, false, runner).has_value(),
               "git publish pre-lib 1.2.3");

    RegistryVersionRecord rec_lib_130a;
    rec_lib_130a.name = "pre-lib";
    rec_lib_130a.vers = "1.3.0-alpha";
    ctx.expect(
        publish_to_registry(lib_130a_src, rec_lib_130a, git_index, false, runner).has_value(),
        "git publish pre-lib 1.3.0-alpha");

    RegistryVersionRecord rec_mid_100;
    rec_mid_100.name = "pre-mid";
    rec_mid_100.vers = "1.0.0";
    rec_mid_100.deps = {RegistryDep{"pre-lib", "^1.2.3", "normal", ""}};
    ctx.expect(publish_to_registry(mid_100_src, rec_mid_100, git_index, false, runner).has_value(),
               "git publish pre-mid 1.0.0");

    RegistryVersionRecord rec_only_130a;
    rec_only_130a.name = "pre-only";
    rec_only_130a.vers = "1.3.0-alpha";
    ctx.expect(
        publish_to_registry(only_130a_src, rec_only_130a, git_index, false, runner).has_value(),
        "git publish pre-only 1.3.0-alpha");

    // 2. Sparse Registry (`sparse+file://`)
    const auto sparse_index = tmp->path() / "sparse_index";
    const auto sparse_pkgs = tmp->path() / "sparse_pkgs";
    ctx.expect(argo::fs::create_directories(sparse_index).has_value(), "mkdir sparse_index");
    ctx.expect(argo::fs::create_directories(sparse_pkgs).has_value(), "mkdir sparse_pkgs");
    ctx.expect(
        argo::fs::write_text_file(
            sparse_index / "config.json",
            std::format(R"({{"dl":"file://{}/{{crate}}-{{version}}.tar.gz","api":""}})",
                        sparse_pkgs.generic_string()))
            .has_value(),
        "write sparse config.json");

    const auto pack_sparse = [&ctx, &sparse_pkgs, &runner](const std::filesystem::path& src_dir,
                                                           std::string_view name,
                                                           std::string_view vers) -> std::string {
        const auto out = sparse_pkgs / std::format("{}-{}.tar.gz", name, vers);
        const auto packed = pack_deterministic_tarball(src_dir, name, vers, out, runner);
        ctx.expect(packed.has_value(), "pack sparse prerelease tarball");
        return packed ? packed->sha256_hex : std::string{};
    };

    const std::string sha_lib_123 = pack_sparse(lib_123_src, "pre-lib", "1.2.3");
    const std::string sha_lib_130a = pack_sparse(lib_130a_src, "pre-lib", "1.3.0-alpha");
    const std::string sha_mid_100 = pack_sparse(mid_100_src, "pre-mid", "1.0.0");
    const std::string sha_only_130a = pack_sparse(only_130a_src, "pre-only", "1.3.0-alpha");

    const auto write_shard = [&ctx, &sparse_index](std::string_view pkg,
                                                   std::span<const RegistryVersionRecord> recs) {
        const auto rel = index_relative_path(pkg);
        ctx.expect(rel.has_value(), "valid shard rel path");
        if (!rel) {
            return;
        }
        ctx.expect(argo::fs::create_directories((sparse_index / *rel).parent_path()).has_value(),
                   "mkdir sparse shard dir");
        ctx.expect(argo::fs::write_text_file(sparse_index / *rel, serialize_index_lines(recs))
                       .has_value(),
                   "write sparse shard");
    };

    const std::vector<RegistryVersionRecord> sp_lib_recs = {
        RegistryVersionRecord{"pre-lib", "1.2.3", "", "MIT", sha_lib_123, "", "",
                              RegistrySourceKind::Tarball, {}, false},
        RegistryVersionRecord{"pre-lib", "1.3.0-alpha", "", "MIT", sha_lib_130a, "", "",
                              RegistrySourceKind::Tarball, {}, false},
    };
    const std::vector<RegistryVersionRecord> sp_mid_recs = {
        RegistryVersionRecord{"pre-mid",
                              "1.0.0",
                              "",
                              "MIT",
                              sha_mid_100,
                              "",
                              "",
                              RegistrySourceKind::Tarball,
                              {RegistryDep{"pre-lib", "^1.2.3", "normal", ""}},
                              false},
    };
    const std::vector<RegistryVersionRecord> sp_only_recs = {
        RegistryVersionRecord{"pre-only", "1.3.0-alpha", "", "MIT", sha_only_130a, "", "",
                              RegistrySourceKind::Tarball, {}, false},
    };
    write_shard("pre-lib", sp_lib_recs);
    write_shard("pre-mid", sp_mid_recs);
    write_shard("pre-only", sp_only_recs);

    // Run identical end-to-end assertions (no lockfile) against BOTH registries!
    const std::vector<std::pair<std::string, std::string>> registries = {
        {"git-index", git_index.generic_string()},
        {"sparse-file", "sparse+file://" + sparse_index.generic_string() + "/"},
    };

    for (const auto& reg_entry : registries) {
        const std::string& label = reg_entry.first;
        const std::string& reg_url = reg_entry.second;
        const auto run_case = [&tmp, &cache_root, &runner, &label, &reg_url](
                                  std::string_view case_name, std::string_view dep_line) {
            const auto app_dir =
                tmp->path() / std::format("app-{}-{}", label, case_name);
            write_pkg(app_dir,
                      std::format("[package]\nname = \"pre-app\"\nversion = \"0.1.0\"\n\n"
                                  "[dependencies]\n{}\n\n"
                                  "[registries.local]\nindex = \"{}\"\n",
                                  dep_line, reg_url));
            ResolveOptions opts;
            opts.write_lockfile = false;
            opts.cache_root = cache_root;
            return resolve_project_dependencies(app_dir, opts, runner);
        };

        // 1. Direct ^1.2.3 -> 1.2.3 (NOT 1.3.0-alpha)
        {
            const auto res = run_case("caret", "pre-lib = \"^1.2.3\"");
            ctx.expect(res.has_value(), std::format("{} ^1.2.3 resolves", label));
            if (res) {
                const auto idx = index_of_pkg(*res, "pre-lib");
                ctx.expect(idx < res->packages.size() && res->packages[idx].version == "1.2.3",
                           std::format("{} ^1.2.3 resolves 1.2.3 (not 1.3.0-alpha)", label));
            }
        }

        // 2. Direct * -> 1.2.3 (NOT 1.3.0-alpha)
        {
            const auto res = run_case("wildcard", "pre-lib = \"*\"");
            ctx.expect(res.has_value(), std::format("{} * resolves", label));
            if (res) {
                const auto idx = index_of_pkg(*res, "pre-lib");
                ctx.expect(idx < res->packages.size() && res->packages[idx].version == "1.2.3",
                           std::format("{} * resolves 1.2.3 (not 1.3.0-alpha)", label));
            }
        }

        // 3. Direct ^1.3.0-alpha -> 1.3.0-alpha
        {
            const auto res = run_case("explicit-pre", "pre-lib = \"^1.3.0-alpha\"");
            ctx.expect(res.has_value(), std::format("{} ^1.3.0-alpha resolves", label));
            if (res) {
                const auto idx = index_of_pkg(*res, "pre-lib");
                ctx.expect(idx < res->packages.size() &&
                               res->packages[idx].version == "1.3.0-alpha",
                           std::format("{} ^1.3.0-alpha resolves 1.3.0-alpha", label));
            }
        }

        // 4. Transitive dep ^1.2.3 -> 1.2.3 (NOT 1.3.0-alpha)
        {
            const auto res = run_case("transitive", "pre-mid = \"^1.0.0\"");
            ctx.expect(res.has_value(), std::format("{} transitive ^1.2.3 resolves", label));
            if (res) {
                const auto idx = index_of_pkg(*res, "pre-lib");
                ctx.expect(idx < res->packages.size() && res->packages[idx].version == "1.2.3",
                           std::format("{} transitive ^1.2.3 resolves 1.2.3 (not 1.3.0-alpha)",
                                       label));
            }
        }

        // 5. Only 1.3.0-alpha available + ^1.2.3 -> resolution FAILS cleanly!
        {
            const auto res = run_case("pre-only-fail", "pre-only = \"^1.2.3\"");
            ctx.expect(!res.has_value(),
                       std::format("{} ^1.2.3 fails cleanly when only 1.3.0-alpha exists", label));
        }
    }
}

void test_target_cfg_manifest_resolution_compat(argo::test::Context& ctx) {
    const auto tmp = argo::test::TempDir::create("res-target-cfg");
    ctx.expect(tmp.has_value(), "created temp dir");
    if (!tmp) {
        return;
    }

    NativeProcessRunner runner;
    write_pkg(tmp->path() / "common-dep", "[package]\nname = \"common-dep\"\nversion = \"0.1.0\"\n");
    write_pkg(tmp->path() / "win-dep", "[package]\nname = \"win-dep\"\nversion = \"0.1.0\"\n");
    write_pkg(tmp->path() / "unix-dep", "[package]\nname = \"unix-dep\"\nversion = \"0.1.0\"\n");

    const auto app_dir = tmp->path() / "xplat-app";
    write_pkg(app_dir,
              "[package]\nname = \"xplat-app\"\nversion = \"0.1.0\"\n\n"
              "[dependencies]\n"
              "common-dep = { path = \"../common-dep\" }\n\n"
              "[target.'cfg(windows)'.dependencies]\n"
              "win-dep = { path = \"../win-dep\" }\n\n"
              "[target.'cfg(unix)'.dependencies]\n"
              "unix-dep = { path = \"../unix-dep\" }\n\n"
              "[target.'cfg(all(unix, clang))'.profile.dev]\n"
              "flags = [\"-fsanitize=address\"]\n");

    // 1. Resolver parses manifests containing [target.'cfg(...)'.*] sections cleanly
    ResolveOptions opts;
    opts.write_lockfile = false;
    opts.cache_root = tmp->path() / "cache";
    const auto res = resolve_project_dependencies(app_dir, opts, runner);
    ctx.expect(res.has_value(), "resolver loads manifest with [target.'cfg(...)'.*] sections");
    if (res) {
        const auto app_idx = index_of_pkg(*res, "xplat-app");
        ctx.expect(app_idx < res->packages.size(), "xplat-app in resolved graph");
        if (app_idx < res->packages.size()) {
            const auto& raw_manifest = res->packages[app_idx].manifest;
            ctx.expect_eq(raw_manifest.target_overrides.size(), std::size_t{3},
                          "resolver retains all 3 target_overrides on loaded manifest");
            const auto win_manifest = argo::manifest::apply_target_overrides(
                raw_manifest, argo::manifest::TargetContext{"windows", "x86_64", "msvc"});
            ctx.expect_eq(win_manifest.dependencies.size(), std::size_t{2},
                          "active-target Windows manifest selects common-dep + win-dep");
            const auto lin_manifest = argo::manifest::apply_target_overrides(
                raw_manifest, argo::manifest::TargetContext{"linux", "x86_64", "clang"});
            ctx.expect_eq(lin_manifest.dependencies.size(), std::size_t{2},
                          "active-target Linux manifest selects common-dep + unix-dep");
        }
    }
}

} // namespace

int main() {
    argo::test::Context ctx;
    test_path_git_registry_and_lockfile_state_machine(ctx);
    test_multi_root_workspace_and_cycle_detection(ctx);
    test_sparse_file_registry_lockfile_and_update(ctx);
    test_features_activation_and_optional_dep_gating(ctx);
    test_registry_prerelease_gating_end_to_end(ctx);
    test_target_cfg_manifest_resolution_compat(ctx);
    return ctx.summary();
}
