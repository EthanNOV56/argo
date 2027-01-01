import std;
import argo.test;
import argo.fs;
import argo.process;
import argo.process.posix;
import argo.sha256;
import argo.semver;
import argo.pubgrub;
import argo.registry;

namespace {

using argo::process::CommandSpec;
using argo::process::PosixProcessRunner;
using argo::pubgrub::solve_pubgrub;
using argo::registry::extract_verified_tarball;
using argo::registry::fetch_registry_package;
using argo::registry::index_relative_path;
using argo::registry::lookup_registry_package;
using argo::registry::pack_deterministic_tarball;
using argo::registry::parse_index_lines;
using argo::registry::parse_index_record;
using argo::registry::publish_to_registry;
using argo::registry::read_registry_config;
using argo::registry::RegistryDep;
using argo::registry::RegistryDependencyProvider;
using argo::registry::RegistrySourceKind;
using argo::registry::RegistryVersionRecord;
using argo::registry::search_registry;
using argo::registry::serialize_index_lines;
using argo::registry::serialize_index_record;
using argo::registry::sync_registry_index;
using argo::registry::yank_in_registry;
using argo::semver::parse_version;
using argo::semver::parse_version_req;
using argo::semver::Version;

void run_cmd_ok(const std::filesystem::path& dir, std::vector<std::string> args,
                PosixProcessRunner& runner) {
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
        std::println(std::cerr, "command failed in '{}': {}", dir.string(),
                     res ? res->stderr_output : res.error());
        std::abort();
    }
}

void test_sharded_paths_and_json_lines(argo::test::Context& ctx) {
    // 1. Sharded paths (Cargo convention)
    {
        const auto p1 = index_relative_path("a");
        const auto p2 = index_relative_path("ab");
        const auto p3 = index_relative_path("foo");
        const auto p4 = index_relative_path("Argo-Core");
        ctx.expect(p1.has_value() && p1->generic_string() == "1/a", "len 1 -> 1/a");
        ctx.expect(p2.has_value() && p2->generic_string() == "2/ab", "len 2 -> 2/ab");
        ctx.expect(p3.has_value() && p3->generic_string() == "3/f/foo", "len 3 -> 3/f/foo");
        ctx.expect(p4.has_value() && p4->generic_string() == "ar/go/argo-core",
                   "len >=4 lowercased -> ar/go/argo-core");

        ctx.expect(!index_relative_path("").has_value(), "empty name rejected");
        ctx.expect(!index_relative_path("../evil").has_value(), "path traversal rejected");
        ctx.expect(!index_relative_path("a/b").has_value(), "slash rejected");
        ctx.expect(!index_relative_path("foo bar").has_value(), "whitespace rejected");
    }

    // 2. JSON Lines round-trip (tarball + git sources + deps + yanked)
    {
        RegistryVersionRecord r1;
        r1.name = "argo-semver";
        r1.vers = "0.1.0";
        r1.description = "SemVer 2.0 interval algebra";
        r1.license = "MIT";
        r1.cksum = "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855";
        r1.source_kind = RegistrySourceKind::Tarball;
        r1.deps = {
            RegistryDep{"argo-core", "^0.1.0", "normal", ""},
            RegistryDep{"test-util", "^1.0.0", "dev", "real-test-util"},
        };
        r1.yanked = false;

        RegistryVersionRecord r2;
        r2.name = "argo-semver";
        r2.vers = "0.2.0";
        r2.description = "Git-backed release";
        r2.source_kind = RegistrySourceKind::Git;
        r2.git_url = "https://example.com/argo-semver.git";
        r2.git_rev = "0123456789abcdef0123456789abcdef01234567";
        r2.yanked = true;

        const std::string line1 = serialize_index_record(r1);
        ctx.expect(!line1.contains('\n'), "single index record has no embedded newlines");
        const auto parsed1 = parse_index_record(line1);
        ctx.expect(parsed1.has_value() && *parsed1 == r1, "tarball record round-trips");

        const std::vector<RegistryVersionRecord> recs = {r1, r2};
        const std::string serialized = serialize_index_lines(recs);
        const auto parsed_all = parse_index_lines(serialized);
        ctx.expect(parsed_all.has_value() && *parsed_all == recs,
                   "multi-line JSON Lines round-trips cleanly");
        // Deterministic serialization check
        ctx.expect_eq(serialize_index_lines(*parsed_all), serialized,
                      "JSON Lines serialization is byte-deterministic");

        ctx.expect(!parse_index_record("{}").has_value(), "missing name/vers rejected");
        ctx.expect(!parse_index_lines(line1 + "\nnot-json\n").has_value(),
                   "malformed line rejected");
    }
}

void test_deterministic_tarball_and_adversarial_extraction(argo::test::Context& ctx) {
    const auto tmp = argo::test::TempDir::create("reg-tar");
    ctx.expect(tmp.has_value(), "created temp dir");
    if (!tmp) {
        return;
    }

    PosixProcessRunner runner;
    const auto pkg_dir = tmp->path() / "sample_pkg";
    ctx.expect(argo::fs::create_directories(pkg_dir / "src").has_value(), "mkdir src");
    ctx.expect(argo::fs::create_directories(pkg_dir / ".git").has_value(), "mkdir .git");
    ctx.expect(argo::fs::create_directories(pkg_dir / "target").has_value(), "mkdir target");
    ctx.expect(argo::fs::create_directories(pkg_dir / ".argo").has_value(), "mkdir .argo");

    ctx.expect(argo::fs::write_text_file(pkg_dir / "Argo.toml", "[package]\nname = \"demo\"\n")
                   .has_value(),
               "write Argo.toml");
    ctx.expect(argo::fs::write_text_file(pkg_dir / "src" / "lib.cppm",
                                         "export module demo;\nexport int x() { return 42; }\n")
                   .has_value(),
               "write lib.cppm");
    ctx.expect(
        argo::fs::write_text_file(pkg_dir / ".git" / "HEAD", "ref: refs/heads/main\n").has_value(),
        "write .git/HEAD");
    ctx.expect(argo::fs::write_text_file(pkg_dir / "target" / "artifact.o", "junk").has_value(),
               "write target/artifact.o");
    ctx.expect(argo::fs::write_text_file(pkg_dir / ".argo" / "cache", "junk").has_value(),
               "write .argo/cache");
    ctx.expect(argo::fs::write_text_file(pkg_dir / ".DS_Store", "junk").has_value(),
               "write .DS_Store");

    // 1. Byte-identical deterministic tarball across distinct file mtimes
    const auto tar1 = tmp->path() / "out1" / "demo-1.0.0.tar.gz";
    const auto tar2 = tmp->path() / "out2" / "demo-1.0.0.tar.gz";
    const auto p1 = pack_deterministic_tarball(pkg_dir, "demo", "1.0.0", tar1, runner);
    ctx.expect(p1.has_value(), "first deterministic pack succeeds");

    // Shift file mtime by +3600s and pack again -> bytes and SHA-256 MUST still match!
    std::error_code mtime_ec;
    const auto old_t = std::filesystem::last_write_time(pkg_dir / "Argo.toml", mtime_ec);
    std::filesystem::last_write_time(pkg_dir / "Argo.toml", old_t + std::chrono::seconds(3600),
                                     mtime_ec);

    const auto p2 = pack_deterministic_tarball(pkg_dir, "demo", "1.0.0", tar2, runner);
    ctx.expect(p2.has_value(), "second deterministic pack succeeds");
    if (p1 && p2) {
        ctx.expect_eq(p1->sha256_hex, p2->sha256_hex,
                      "deterministic tarball SHA-256 identical across mtime changes");
        const auto b1 = argo::fs::read_text_file(tar1);
        const auto b2 = argo::fs::read_text_file(tar2);
        ctx.expect(b1.has_value() && b2.has_value() && *b1 == *b2,
                   "deterministic tarballs are byte-for-byte identical");
    }

    // 2. Verified extraction succeeds and excluded entries are absent
    if (p1) {
        const auto extracted = tmp->path() / "extracted_ok";
        const auto ex_res = extract_verified_tarball(tar1, p1->sha256_hex, extracted, runner);
        ctx.expect(ex_res.has_value(), "valid tarball extracts cleanly");
        ctx.expect(argo::fs::exists(extracted / "Argo.toml").value_or(false),
                   "Argo.toml extracted");
        ctx.expect(argo::fs::exists(extracted / "src" / "lib.cppm").value_or(false),
                   "src/lib.cppm extracted");
        ctx.expect(!argo::fs::exists(extracted / ".git").value_or(true), ".git excluded");
        ctx.expect(!argo::fs::exists(extracted / "target").value_or(true), "target excluded");
        ctx.expect(!argo::fs::exists(extracted / ".argo").value_or(true), ".argo excluded");
        ctx.expect(!argo::fs::exists(extracted / ".DS_Store").value_or(true), ".DS_Store excluded");

        // 3. Adversarial: bad SHA-256 checksum rejected BEFORE extraction
        const auto bad_dest = tmp->path() / "bad_cksum_dest";
        const std::string wrong_sha(64, '0');
        const auto bad_cksum = extract_verified_tarball(tar1, wrong_sha, bad_dest, runner);
        ctx.expect(!bad_cksum.has_value(), "bad SHA-256 rejected");
        if (!bad_cksum) {
            ctx.expect(bad_cksum.error().contains("SHA-256"), "error mentions SHA-256");
        }
        ctx.expect(!argo::fs::exists(bad_dest).value_or(true),
                   "destination not created on checksum failure");
    }

    // 4. Adversarial: path-traversal tarball (`../escape.txt`) rejected even with valid SHA-256!
    {
        const auto evil_stage = tmp->path() / "evil_trav" / "sub";
        ctx.expect(argo::fs::create_directories(evil_stage).has_value(), "mkdir evil_stage");
        ctx.expect(argo::fs::write_text_file(tmp->path() / "evil_trav" / "escape.txt", "pwned")
                       .has_value(),
                   "write escape.txt");
        const auto evil_tar = tmp->path() / "evil_traversal.tar.gz";
        // GNU tar allows storing `../escape.txt` with `-P`
        run_cmd_ok(evil_stage, {"tar", "-czf", evil_tar.string(), "-P", "../escape.txt"}, runner);
        const auto evil_sha = argo::sha256::sha256_file(evil_tar);
        ctx.expect(evil_sha.has_value(), "hashed evil traversal tar");

        const auto trav_dest = tmp->path() / "trav_dest";
        const auto res = extract_verified_tarball(evil_tar, *evil_sha, trav_dest, runner);
        ctx.expect(!res.has_value(), "path traversal tarball rejected");
        if (!res) {
            ctx.expect(res.error().contains("unsafe archive entry"),
                       "error reports unsafe archive entry");
        }
        ctx.expect(!argo::fs::exists(trav_dest).value_or(true),
                   "dest_dir not created on path traversal rejection");
    }

    // 5. Adversarial: symlink escape tarball (`badlink -> ../../etc/passwd`) rejected!
    {
        const auto sym_stage = tmp->path() / "evil_sym";
        ctx.expect(argo::fs::create_directories(sym_stage / "pkg-1.0.0").has_value(),
                   "mkdir sym_stage");
        std::error_code sym_ec;
        std::filesystem::create_symlink("../../etc/passwd", sym_stage / "pkg-1.0.0" / "badlink",
                                        sym_ec);
        ctx.expect(!sym_ec, "created test symlink");
        const auto sym_tar = tmp->path() / "evil_symlink.tar.gz";
        run_cmd_ok(sym_stage, {"tar", "-czf", sym_tar.string(), "pkg-1.0.0"}, runner);
        const auto sym_sha = argo::sha256::sha256_file(sym_tar);
        ctx.expect(sym_sha.has_value(), "hashed evil symlink tar");

        const auto sym_dest = tmp->path() / "sym_dest";
        const auto res = extract_verified_tarball(sym_tar, *sym_sha, sym_dest, runner);
        ctx.expect(!res.has_value(), "symlink escape tarball rejected");
        if (!res) {
            ctx.expect(res.error().contains("unsafe symlink target"),
                       "error reports unsafe symlink target");
        }
        ctx.expect(!argo::fs::exists(sym_dest).value_or(true),
                   "dest_dir not created on symlink rejection");
    }
}

void test_end_to_end_local_git_registry(argo::test::Context& ctx) {
    const auto tmp = argo::test::TempDir::create("reg-e2e");
    ctx.expect(tmp.has_value(), "created temp dir");
    if (!tmp) {
        return;
    }

    PosixProcessRunner runner;
    const auto reg_root = tmp->path() / "registry";
    const auto index_origin = reg_root / "index";
    const auto packages_store = reg_root / "packages";
    const auto cache_root = tmp->path() / "cache";

    ctx.expect(argo::fs::create_directories(index_origin).has_value(), "mkdir index_origin");
    ctx.expect(argo::fs::create_directories(packages_store).has_value(), "mkdir packages_store");

    // Initialize local Git Index repository with config.json
    run_cmd_ok(index_origin, {"git", "init", "-b", "main"}, runner);
    const std::string cfg_json =
        std::format("{{\"dl\":\"file://{}/{{crate}}-{{version}}.tar.gz\",\"api\":\"file://{}\"}}\n",
                    packages_store.generic_string(), reg_root.generic_string());
    ctx.expect(argo::fs::write_text_file(index_origin / "config.json", cfg_json).has_value(),
               "write config.json");
    run_cmd_ok(index_origin, {"git", "add", "config.json"}, runner);
    run_cmd_ok(index_origin, {"git", "commit", "-m", "Init registry index"}, runner);

    const auto cfg_check = read_registry_config(index_origin);
    ctx.expect(cfg_check.has_value() && cfg_check->dl.contains("{crate}-{version}.tar.gz"),
               "read_registry_config parses dl template");

    // Prepare package source directories: math-lib 1.0.0, math-lib 1.1.0, app-lib 1.0.0
    const auto math10_dir = tmp->path() / "src_math_10";
    const auto math11_dir = tmp->path() / "src_math_11";
    const auto applib_dir = tmp->path() / "src_applib_10";
    ctx.expect(argo::fs::create_directories(math10_dir / "src").has_value(), "mkdir math10");
    ctx.expect(argo::fs::create_directories(math11_dir / "src").has_value(), "mkdir math11");
    ctx.expect(argo::fs::create_directories(applib_dir / "src").has_value(), "mkdir applib");
    ctx.expect(argo::fs::write_text_file(math10_dir / "src" / "math.cppm",
                                         "export module math; export int ver() { return 10; }\n")
                   .has_value(),
               "write math 1.0");
    ctx.expect(argo::fs::write_text_file(math11_dir / "src" / "math.cppm",
                                         "export module math; export int ver() { return 11; }\n")
                   .has_value(),
               "write math 1.1");
    ctx.expect(argo::fs::write_text_file(applib_dir / "src" / "applib.cppm",
                                         "export module applib; import math;\n")
                   .has_value(),
               "write applib 1.0");

    // 1. Dry-run publish must NOT write tarball or index record
    RegistryVersionRecord m10_meta;
    m10_meta.name = "math-lib";
    m10_meta.vers = "1.0.0";
    m10_meta.description = "Fast C++23 math utilities";
    m10_meta.license = "MIT";
    {
        const auto dry =
            publish_to_registry(math10_dir, m10_meta, index_origin, /*dry_run=*/true, runner);
        ctx.expect(dry.has_value() && dry->cksum.size() == 64, "dry-run computes valid SHA-256");
        const auto lookup = lookup_registry_package(index_origin, "math-lib");
        ctx.expect(lookup.has_value() && lookup->empty(), "dry-run does not modify index");
        ctx.expect(!argo::fs::exists(packages_store / "math-lib-1.0.0.tar.gz").value_or(true),
                   "dry-run does not write tarball to package store");
    }

    // 2. Real publish of math-lib 1.0.0, math-lib 1.1.0, and app-lib 1.0.0
    const auto pub_m10 =
        publish_to_registry(math10_dir, m10_meta, index_origin, /*dry_run=*/false, runner);
    ctx.expect(pub_m10.has_value(), "publish math-lib 1.0.0 succeeds");

    // Duplicate version publish must be rejected
    ctx.expect(!publish_to_registry(math10_dir, m10_meta, index_origin, false, runner).has_value(),
               "duplicate publish rejected");

    RegistryVersionRecord m11_meta = m10_meta;
    m11_meta.vers = "1.1.0";
    const auto pub_m11 =
        publish_to_registry(math11_dir, m11_meta, index_origin, /*dry_run=*/false, runner);
    ctx.expect(pub_m11.has_value(), "publish math-lib 1.1.0 succeeds");

    RegistryVersionRecord app_meta;
    app_meta.name = "app-lib";
    app_meta.vers = "1.0.0";
    app_meta.description = "Application layer built on math";
    app_meta.deps = {
        RegistryDep{"math-lib", "^1.0.0", "normal", ""},
        RegistryDep{"nonexistent-dev-only", "^9.0.0", "dev", ""}, // must NOT leak!
    };
    const auto pub_app =
        publish_to_registry(applib_dir, app_meta, index_origin, /*dry_run=*/false, runner);
    ctx.expect(pub_app.has_value(), "publish app-lib 1.0.0 succeeds");

    // 3. Sync registry index into cache (online clone, then offline hit)
    const auto synced =
        sync_registry_index(index_origin.string(), cache_root, /*offline=*/false, runner);
    ctx.expect(synced.has_value(), "sync_registry_index online clone succeeds");
    if (!synced) {
        return;
    }
    const auto synced_off =
        sync_registry_index(index_origin.string(), cache_root, /*offline=*/true, runner);
    ctx.expect(synced_off.has_value() && *synced_off == *synced,
               "sync_registry_index offline hit reuses cached index");

    // 4. Search registry (case-insensitive substring on name/description)
    {
        const auto hits = search_registry(*synced, "MATH", 10);
        ctx.expect(hits.has_value(), "search_registry succeeds");
        if (hits) {
            ctx.expect_eq(hits->size(), std::size_t{2}, "matches both app-lib and math-lib");
            ctx.expect_eq((*hits)[0].name, std::string("app-lib"), "sorted hit 0: app-lib");
            ctx.expect_eq((*hits)[1].name, std::string("math-lib"), "sorted hit 1: math-lib");
            ctx.expect_eq((*hits)[1].latest_version, std::string("1.1.0"),
                          "latest math-lib is 1.1.0");
        }
    }

    // 5. PubGrub resolution over synced Git Index
    {
        RegistryDependencyProvider provider(*synced);
        provider.set_local_dependencies(
            "my-root", *parse_version("0.1.0"),
            {argo::pubgrub::Dependency{"app-lib", parse_version_req("^1.0.0")->to_version_set()}});
        const auto sol = solve_pubgrub("my-root", *parse_version("0.1.0"), provider);
        ctx.expect(sol.has_value(), "PubGrub solves over RegistryDependencyProvider");
        if (sol) {
            ctx.expect_eq(sol->packages.at("app-lib").to_string(), std::string("1.0.0"),
                          "resolved app-lib 1.0.0");
            ctx.expect_eq(sol->packages.at("math-lib").to_string(), std::string("1.1.0"),
                          "resolved highest math-lib 1.1.0");
            ctx.expect(!sol->packages.contains("nonexistent-dev-only"),
                       "dev dependency did NOT leak to dependent");
        }
    }

    // 6. Fetch & extract math-lib 1.1.0 from synced registry
    if (pub_m11) {
        const auto fetched =
            fetch_registry_package(*synced, *pub_m11, cache_root, /*offline=*/false, runner);
        ctx.expect(fetched.has_value(), "fetch_registry_package succeeds");
        if (fetched) {
            const auto code = argo::fs::read_text_file(*fetched / "src" / "math.cppm");
            ctx.expect(code.has_value() && code->contains("return 11"),
                       "extracted math-lib 1.1.0 source matches");
        }
        // Corrupt the cached tarball and confirm cached reuse aborts on SHA-256 mismatch!
        const std::string reg_hash =
            argo::sha256::sha256_hex(synced->lexically_normal().string()).substr(0, 16);
        const auto cached_tar =
            cache_root / "registry" / "cache" / reg_hash / "math-lib-1.1.0.tar.gz";
        ctx.expect(argo::fs::write_text_file(cached_tar, "corrupted bytes").has_value(),
                   "corrupt cached tarball");
        const auto tampered =
            fetch_registry_package(*synced, *pub_m11, cache_root, /*offline=*/true, runner);
        ctx.expect(!tampered.has_value(), "tampered cached tarball rejected on reuse");
    }

    // 7. Yank math-lib 1.1.0 -> re-sync -> search/unlocked-solve skip 1.1.0, locked-solve keeps it!
    ctx.expect(
        yank_in_registry(index_origin, "math-lib", "1.1.0", /*undo=*/false, runner).has_value(),
        "yank math-lib 1.1.0 succeeds");
    const auto resynced =
        sync_registry_index(index_origin.string(), cache_root, /*offline=*/false, runner);
    ctx.expect(resynced.has_value(), "re-sync after yank succeeds");

    if (resynced) {
        const auto hits = search_registry(*resynced, "math-lib", 10);
        ctx.expect(hits.has_value() && hits->size() == 1 && (*hits)[0].latest_version == "1.0.0",
                   "search excludes yanked 1.1.0 and shows 1.0.0");

        RegistryDependencyProvider provider(*resynced);
        provider.set_local_dependencies(
            "my-root", *parse_version("0.1.0"),
            {argo::pubgrub::Dependency{"app-lib", parse_version_req("^1.0.0")->to_version_set()}});

        const auto unlocked = solve_pubgrub("my-root", *parse_version("0.1.0"), provider);
        ctx.expect(unlocked.has_value(), "unlocked solve falls back to non-yanked 1.0.0");
        if (unlocked) {
            ctx.expect_eq(unlocked->packages.at("math-lib").to_string(), std::string("1.0.0"),
                          "unlocked picks non-yanked math-lib 1.0.0");
        }

        const std::map<std::string, Version, std::less<>> locked_hints = {
            {"math-lib", *parse_version("1.1.0")},
        };
        const auto locked =
            solve_pubgrub("my-root", *parse_version("0.1.0"), provider, locked_hints);
        ctx.expect(locked.has_value(), "locked solve allows pinned yanked 1.1.0");
        if (locked) {
            ctx.expect_eq(locked->packages.at("math-lib").to_string(), std::string("1.1.0"),
                          "locked picks pinned yanked math-lib 1.1.0");
        }
    }

    // 8. Unyank math-lib 1.1.0 -> re-sync -> 1.1.0 is selectable again!
    ctx.expect(
        yank_in_registry(index_origin, "math-lib", "1.1.0", /*undo=*/true, runner).has_value(),
        "unyank math-lib 1.1.0 succeeds");
    const auto resynced2 =
        sync_registry_index(index_origin.string(), cache_root, /*offline=*/false, runner);
    ctx.expect(resynced2.has_value(), "re-sync after unyank succeeds");
    if (resynced2) {
        RegistryDependencyProvider provider(*resynced2);
        provider.set_local_dependencies(
            "my-root", *parse_version("0.1.0"),
            {argo::pubgrub::Dependency{"app-lib", parse_version_req("^1.0.0")->to_version_set()}});
        const auto sol = solve_pubgrub("my-root", *parse_version("0.1.0"), provider);
        ctx.expect(sol.has_value() && sol->packages.at("math-lib").to_string() == "1.1.0",
                   "unyanked math-lib 1.1.0 is selected again");
    }

    // 9. Git-backed RegistryVersionRecord fetch via fetch_registry_package
    {
        const auto git_pkg = tmp->path() / "git_reg_pkg";
        ctx.expect(argo::fs::create_directories(git_pkg).has_value(), "mkdir git_reg_pkg");
        run_cmd_ok(git_pkg, {"git", "init", "-b", "main"}, runner);
        ctx.expect(
            argo::fs::write_text_file(git_pkg / "hello.txt", "from-git-registry").has_value(),
            "write hello.txt");
        run_cmd_ok(git_pkg, {"git", "add", "hello.txt"}, runner);
        run_cmd_ok(git_pkg, {"git", "commit", "-m", "Init"}, runner);

        CommandSpec sha_cmd;
        sha_cmd.args = {"git", "rev-parse", "HEAD"};
        sha_cmd.working_dir = git_pkg;
        sha_cmd.capture_output = true;
        sha_cmd.capture_stderr_separately = true;
        const auto sha_res = runner.run(sha_cmd);
        ctx.expect(sha_res.has_value() && sha_res->exit_code == 0, "got git pkg SHA");
        std::string rev = sha_res ? sha_res->stdout_output : "";
        while (!rev.empty() && (rev.back() == '\n' || rev.back() == '\r')) {
            rev.pop_back();
        }

        RegistryVersionRecord git_rec;
        git_rec.name = "git-lib";
        git_rec.vers = "0.1.0";
        git_rec.source_kind = RegistrySourceKind::Git;
        git_rec.git_url = git_pkg.string();
        git_rec.git_rev = rev;

        const auto fetched =
            fetch_registry_package(*synced, git_rec, cache_root, /*offline=*/false, runner);
        ctx.expect(fetched.has_value(), "fetch_registry_package handles Git source kind");
        if (fetched) {
            const auto text = argo::fs::read_text_file(*fetched / "hello.txt");
            ctx.expect(text.has_value() && *text == "from-git-registry",
                       "git-backed registry package content matches");
        }
    }
}

void test_registry_prerelease_gating(argo::test::Context& ctx) {
    const auto tmp = argo::test::TempDir::create("reg-prerelease");
    ctx.expect(tmp.has_value(), "created temp dir");
    if (!tmp) {
        return;
    }

    PosixProcessRunner runner;
    const auto reg_root = tmp->path() / "registry";
    const auto index_origin = reg_root / "index";
    const auto packages_store = reg_root / "packages";
    const auto cache_root = tmp->path() / "cache";

    ctx.expect(argo::fs::create_directories(index_origin).has_value(), "mkdir index_origin");
    ctx.expect(argo::fs::create_directories(packages_store).has_value(), "mkdir packages_store");

    run_cmd_ok(index_origin, {"git", "init", "-b", "main"}, runner);
    const std::string cfg_json =
        std::format("{{\"dl\":\"file://{}/{{crate}}-{{version}}.tar.gz\",\"api\":\"file://{}\"}}\n",
                    packages_store.generic_string(), reg_root.generic_string());
    ctx.expect(argo::fs::write_text_file(index_origin / "config.json", cfg_json).has_value(),
               "write config.json");
    run_cmd_ok(index_origin, {"git", "add", "config.json"}, runner);
    run_cmd_ok(index_origin, {"git", "commit", "-m", "Init prerelease test index"}, runner);

    const auto make_src = [&ctx, &tmp](std::string_view tag) -> std::filesystem::path {
        const auto dir = tmp->path() / "src" / std::string(tag);
        ctx.expect(argo::fs::create_directories(dir / "src").has_value(), "mkdir src");
        ctx.expect(
            argo::fs::write_text_file(dir / "src" / "lib.cppm", "export module m;\n").has_value(),
            "write lib.cppm");
        return dir;
    };

    // Publish pre-lib 1.2.3 and 1.3.0-alpha
    RegistryVersionRecord lib_stable;
    lib_stable.name = "pre-lib";
    lib_stable.vers = "1.2.3";
    ctx.expect(
        publish_to_registry(make_src("lib-123"), lib_stable, index_origin, false, runner)
            .has_value(),
        "publish pre-lib 1.2.3");

    RegistryVersionRecord lib_pre;
    lib_pre.name = "pre-lib";
    lib_pre.vers = "1.3.0-alpha";
    ctx.expect(
        publish_to_registry(make_src("lib-130a"), lib_pre, index_origin, false, runner).has_value(),
        "publish pre-lib 1.3.0-alpha");

    // Publish pre-mid 1.0.0 depending transitively on pre-lib ^1.2.3
    RegistryVersionRecord mid_rec;
    mid_rec.name = "pre-mid";
    mid_rec.vers = "1.0.0";
    mid_rec.deps = {RegistryDep{"pre-lib", "^1.2.3", "normal", ""}};
    ctx.expect(
        publish_to_registry(make_src("mid-100"), mid_rec, index_origin, false, runner).has_value(),
        "publish pre-mid 1.0.0");

    // Publish pre-only 1.3.0-alpha (no stable version exists)
    RegistryVersionRecord only_pre;
    only_pre.name = "pre-only";
    only_pre.vers = "1.3.0-alpha";
    ctx.expect(
        publish_to_registry(make_src("only-130a"), only_pre, index_origin, false, runner)
            .has_value(),
        "publish pre-only 1.3.0-alpha");

    const auto synced =
        sync_registry_index(index_origin.string(), cache_root, /*offline=*/false, runner);
    ctx.expect(synced.has_value(), "sync prerelease registry index");
    if (!synced) {
        return;
    }

    const auto solve_direct = [&synced](std::string_view pkg, std::string_view req_str) {
        RegistryDependencyProvider provider(*synced);
        const auto root_v = *parse_version("0.1.0");
        const auto req = *parse_version_req(req_str);
        provider.set_local_dependencies(
            "root", root_v,
            {argo::pubgrub::Dependency{std::string(pkg),
                                       provider.requirement_to_version_set(pkg, req)}});
        return solve_pubgrub("root", root_v, provider);
    };

    // 1. ^1.2.3 -> 1.2.3 (NOT 1.3.0-alpha)
    {
        const auto sol = solve_direct("pre-lib", "^1.2.3");
        ctx.expect(sol.has_value(), "registry ^1.2.3 solves");
        if (sol) {
            ctx.expect_eq(sol->packages.at("pre-lib").to_string(), std::string("1.2.3"),
                          "registry ^1.2.3 selects 1.2.3, not 1.3.0-alpha");
        }
    }

    // 2. * -> 1.2.3 (NOT 1.3.0-alpha)
    {
        const auto sol = solve_direct("pre-lib", "*");
        ctx.expect(sol.has_value(), "registry * solves");
        if (sol) {
            ctx.expect_eq(sol->packages.at("pre-lib").to_string(), std::string("1.2.3"),
                          "registry * selects 1.2.3, not 1.3.0-alpha");
        }
    }

    // 3. ^1.3.0-alpha -> 1.3.0-alpha
    {
        const auto sol = solve_direct("pre-lib", "^1.3.0-alpha");
        ctx.expect(sol.has_value(), "registry ^1.3.0-alpha solves");
        if (sol) {
            ctx.expect_eq(sol->packages.at("pre-lib").to_string(), std::string("1.3.0-alpha"),
                          "registry ^1.3.0-alpha selects 1.3.0-alpha");
        }
    }

    // 4. Transitive dep ^1.2.3 -> 1.2.3 (NOT 1.3.0-alpha)
    {
        const auto sol = solve_direct("pre-mid", "^1.0.0");
        ctx.expect(sol.has_value(), "registry transitive ^1.2.3 solves");
        if (sol) {
            ctx.expect_eq(sol->packages.at("pre-lib").to_string(), std::string("1.2.3"),
                          "registry transitive ^1.2.3 selects 1.2.3, not 1.3.0-alpha");
        }
    }

    // 5. Only 1.3.0-alpha available + ^1.2.3 -> FAILS cleanly!
    {
        const auto sol = solve_direct("pre-only", "^1.2.3");
        ctx.expect(!sol.has_value(), "registry ^1.2.3 fails cleanly when only 1.3.0-alpha exists");
    }
}

} // namespace

int main() {
    argo::test::Context ctx;
    test_sharded_paths_and_json_lines(ctx);
    test_deterministic_tarball_and_adversarial_extraction(ctx);
    test_end_to_end_local_git_registry(ctx);
    test_registry_prerelease_gating(ctx);
    return ctx.summary();
}
