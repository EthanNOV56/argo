import std;
import argo.test;
import argo.fs;
import argo.process;
import argo.process.native;
import argo.sha256;
import argo.semver;
import argo.pubgrub;
import argo.registry;
import argo.sparse_registry;

namespace {

using argo::process::CommandSpec;
using argo::process::NativeProcessRunner;
using argo::process::ProcessResult;
using argo::process::ProcessRunner;
using argo::pubgrub::Dependency;
using argo::pubgrub::solve_pubgrub;
using argo::registry::index_relative_path;
using argo::registry::pack_deterministic_tarball;
using argo::registry::RegistryDep;
using argo::registry::RegistrySourceKind;
using argo::registry::RegistryVersionRecord;
using argo::registry::serialize_index_lines;
using argo::semver::parse_version;
using argo::semver::parse_version_req;
using argo::sparse_registry::decode_sparse_cache;
using argo::sparse_registry::encode_sparse_cache;
using argo::sparse_registry::fetch_sparse_config;
using argo::sparse_registry::fetch_sparse_package;
using argo::sparse_registry::fetch_sparse_package_records;
using argo::sparse_registry::is_sparse_registry_url;
using argo::sparse_registry::normalize_sparse_url;
using argo::sparse_registry::parse_http_headers;
using argo::sparse_registry::read_sparse_cache;
using argo::sparse_registry::sparse_package_cache_path;
using argo::sparse_registry::SparseCacheEntry;
using argo::sparse_registry::SparseRegistryDependencyProvider;
using argo::sparse_registry::strip_sparse_prefix;
using argo::sparse_registry::write_sparse_cache_atomic;

struct MockHttpReply {
    int curl_exit = 0;
    std::string raw_headers;
    std::string body;
    std::string stderr_text;
};

class MockCurlRunner final : public ProcessRunner {
  public:
    std::vector<CommandSpec> calls;
    std::deque<MockHttpReply> replies;

    [[nodiscard]] std::expected<ProcessResult, std::string> run(const CommandSpec& spec) override {
        calls.push_back(spec);
        if (replies.empty()) {
            return std::unexpected("unexpected curl call with no queued mock reply");
        }
        MockHttpReply rep = std::move(replies.front());
        replies.pop_front();

        // Write simulated `-D <hdr>` and `-o <body>` files when curl succeeds.
        if (rep.curl_exit == 0) {
            for (std::size_t i = 0; i + 1 < spec.args.size(); ++i) {
                if (spec.args[i] == "-D") {
                    if (auto w = argo::fs::write_text_file(spec.args[i + 1], rep.raw_headers); !w) {
                        return std::unexpected(w.error());
                    }
                } else if (spec.args[i] == "-o" || spec.args[i] == "--output") {
                    if (auto w = argo::fs::write_text_file(spec.args[i + 1], rep.body); !w) {
                        return std::unexpected(w.error());
                    }
                }
            }
        }
        return ProcessResult{rep.curl_exit, rep.stderr_text, {}, rep.stderr_text};
    }
};

[[nodiscard]] bool has_header(const CommandSpec& spec, std::string_view expected_header) {
    for (std::size_t i = 0; i + 1 < spec.args.size(); ++i) {
        if (spec.args[i] == "-H" && spec.args[i + 1] == expected_header) {
            return true;
        }
    }
    return false;
}

void test_url_helpers(argo::test::Context& ctx) {
    ctx.expect(is_sparse_registry_url("sparse+https://index.crates.io/"),
               "sparse+https:// recognized");
    ctx.expect(is_sparse_registry_url("sparse+http://localhost:8080/index"),
               "sparse+http:// recognized");
    ctx.expect(is_sparse_registry_url("sparse+file:///tmp/sparse-index/"),
               "sparse+file:// recognized");
    ctx.expect(is_sparse_registry_url("sparse+file:///C:/argo/sparse-index/"),
               "sparse+file:///C:/ recognized");
    ctx.expect(is_sparse_registry_url("sparse+file://C:/argo/sparse-index/"),
               "sparse+file://C:/ recognized");
    ctx.expect(!is_sparse_registry_url("https://index.crates.io/"), "plain https:// rejected");
    ctx.expect(!is_sparse_registry_url("file:///tmp/index"), "plain file:// rejected");
    ctx.expect(!is_sparse_registry_url("git+https://example.com/index.git"),
               "git+https:// rejected");
    ctx.expect(!is_sparse_registry_url(""), "empty url rejected");

    ctx.expect_eq(strip_sparse_prefix("sparse+https://example.org/idx/"),
                  std::string_view("https://example.org/idx/"), "strip sparse+ from https");
    ctx.expect_eq(strip_sparse_prefix("sparse+file:///abs/path"),
                  std::string_view("file:///abs/path"), "strip sparse+ from file");
    ctx.expect_eq(strip_sparse_prefix("https://already-stripped/"),
                  std::string_view("https://already-stripped/"), "non-sparse unchanged");

    ctx.expect_eq(normalize_sparse_url("sparse+https://example.org/idx"),
                  std::string("sparse+https://example.org/idx/"), "trailing slash appended");
    ctx.expect_eq(normalize_sparse_url("sparse+https://example.org/idx/"),
                  std::string("sparse+https://example.org/idx/"),
                  "existing trailing slash preserved");
}

void test_http_header_parser_redirects_and_case(argo::test::Context& ctx) {
    // 1. Multi-hop redirect chain (301 -> 307 -> HTTP/2 200) with mixed-case headers
    const std::string multi_hop = "HTTP/1.1 301 Moved Permanently\r\n"
                                  "Location: https://mirror1.example.org/ar/go/argo-core\r\n"
                                  "ETag: \"stale-hop1-etag\"\r\n"
                                  "Last-Modified: Mon, 01 Jan 2020 00:00:00 GMT\r\n"
                                  "\r\n"
                                  "HTTP/1.1 307 Temporary Redirect\r\n"
                                  "Location: https://cdn.example.org/ar/go/argo-core\r\n"
                                  "\r\n"
                                  "HTTP/2 200\r\n"
                                  "Content-Type: text/plain\r\n"
                                  "eTaG:   W/\"final-etag-99\"  \r\n"
                                  "lAsT-mOdIfIeD: Tue, 15 Nov 2025 12:45:26 GMT\r\n"
                                  "\r\n";

    const auto h1 = parse_http_headers(multi_hop);
    ctx.expect(h1.has_value(), "multi-hop headers parsed");
    if (h1) {
        ctx.expect_eq(h1->status_code, 200, "final hop status 200");
        ctx.expect_eq(h1->etag, std::string("W/\"final-etag-99\""),
                      "final hop case-insensitive ETag");
        ctx.expect_eq(h1->last_modified, std::string("Tue, 15 Nov 2025 12:45:26 GMT"),
                      "final hop case-insensitive Last-Modified");
    }

    // 2. 304 Not Modified (LF line endings)
    const auto h304 = parse_http_headers("HTTP/1.1 304 Not Modified\nETag: \"keep\"\n\n");
    ctx.expect(h304.has_value() && h304->status_code == 304 && h304->etag == "\"keep\"",
               "304 Not Modified parsed");

    // 3. 404 Not Found
    const auto h404 = parse_http_headers("HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n\r\n");
    ctx.expect(h404.has_value() && h404->status_code == 404, "404 Not Found parsed");

    // 4. Invalid/empty header blocks rejected
    ctx.expect(!parse_http_headers("").has_value(), "empty headers rejected");
    ctx.expect(!parse_http_headers("Not-An-Http-Header: value\r\n\r\n").has_value(),
               "missing status line rejected");
}

void test_cache_framing_round_trip_and_corruption(argo::test::Context& ctx) {
    const auto tmp = argo::test::TempDir::create("sparse-cache-frame");
    ctx.expect(tmp.has_value(), "created temp dir");
    if (!tmp) {
        return;
    }

    const SparseCacheEntry orig{
        "\"etag-abc-123\"",
        "Wed, 21 Oct 2025 07:28:00 GMT",
        "{\"name\":\"foo\",\"vers\":\"1.0.0\"}\n{\"name\":\"foo\",\"vers\":\"1.1.0\"}\n",
    };

    const std::string encoded = encode_sparse_cache(orig);
    const auto decoded = decode_sparse_cache(encoded);
    ctx.expect(decoded.has_value() && *decoded == orig, "binary cache framing round-trips");

    // Adversarial corruption checks
    ctx.expect(!decode_sparse_cache("BADMAGIC000000000000").has_value(), "bad magic rejected");
    ctx.expect(!decode_sparse_cache(encoded.substr(0, encoded.size() - 1)).has_value(),
               "truncated payload rejected");
    ctx.expect(!decode_sparse_cache(encoded + "X").has_value(), "trailing bytes rejected");

    // Disk atomic write + read round-trip
    const auto cache_file = tmp->path() / "nested" / "foo.cache";
    ctx.expect(write_sparse_cache_atomic(cache_file, orig).has_value(),
               "write_sparse_cache_atomic succeeds");
    const auto on_disk = read_sparse_cache(cache_file);
    ctx.expect(on_disk.has_value() && on_disk->has_value() && **on_disk == orig,
               "read_sparse_cache round-trips on disk");

    // Missing cache file returns empty optional (not error)
    const auto missing = read_sparse_cache(tmp->path() / "absent.cache");
    ctx.expect(missing.has_value() && !missing->has_value(), "absent cache file returns nullopt");
}

void test_mocked_http_200_304_offline_and_errors(argo::test::Context& ctx) {
    const auto tmp = argo::test::TempDir::create("sparse-http-mock");
    ctx.expect(tmp.has_value(), "created temp dir");
    if (!tmp) {
        return;
    }

    const std::string url = "sparse+https://index.example.org/";
    const auto cache_root = tmp->path() / "cache";

    RegistryVersionRecord rec;
    rec.name = "argo-demo";
    rec.vers = "1.2.3";
    rec.description = "Demo sparse package";
    rec.cksum = argo::sha256::sha256_hex("dummy-tarball");
    rec.source_kind = RegistrySourceKind::Tarball;
    const std::string body = serialize_index_lines(std::span{&rec, 1});

    MockCurlRunner mock;

    // 1. Cold fetch -> 302 redirect + 200 OK with ETag
    mock.replies.push_back(MockHttpReply{
        0,
        "HTTP/1.1 302 Found\r\nLocation: https://cdn.example.org/ar/go/argo-demo\r\n\r\n"
        "HTTP/2 200\r\nETag: \"v1-etag\"\r\n\r\n",
        body,
        {},
    });

    const auto r1 = fetch_sparse_package_records(url, "argo-demo", cache_root, false, mock);
    ctx.expect(r1.has_value() && r1->size() == 1 && (*r1)[0] == rec,
               "initial 200 OK fetch parses records");
    ctx.expect_eq(mock.calls.size(), std::size_t{1}, "1 curl invocation on cold fetch");
    if (!mock.calls.empty()) {
        ctx.expect(has_header(mock.calls[0], "Accept: text/plain"),
                   "Accept: text/plain header sent");
        ctx.expect(!has_header(mock.calls[0], "If-None-Match: \"v1-etag\""),
                   "no If-None-Match on cold fetch");
        const bool has_empty_arg =
            std::ranges::any_of(mock.calls[0].args, [](const std::string& a) { return a.empty(); });
        ctx.expect(!has_empty_arg, "curl argv contains no empty string arguments");
    }

    const auto cache_path = sparse_package_cache_path(url, "argo-demo", cache_root);
    ctx.expect(cache_path.has_value() && argo::fs::exists(*cache_path).value_or(false),
               "cache file persisted at sparse-<hash16>/<shard>.cache");

    // 2. Warm fetch -> sends If-None-Match -> server returns 304 Not Modified
    mock.replies.push_back(MockHttpReply{
        0,
        "HTTP/2 304\r\n\r\n",
        "",
        {},
    });
    const auto r2 = fetch_sparse_package_records(url, "argo-demo", cache_root, false, mock);
    ctx.expect(r2.has_value() && r2->size() == 1 && (*r2)[0] == rec,
               "304 Not Modified reuses cached records");
    ctx.expect_eq(mock.calls.size(), std::size_t{2}, "second curl invocation for revalidation");
    if (mock.calls.size() >= 2) {
        ctx.expect(has_header(mock.calls[1], "If-None-Match: \"v1-etag\""),
                   "If-None-Match sent on warm fetch");
    }

    // 3. Offline fetch -> ZERO curl calls, serves from cache!
    const auto r3 = fetch_sparse_package_records(url, "argo-demo", cache_root, true, mock);
    ctx.expect(r3.has_value() && r3->size() == 1 && (*r3)[0] == rec,
               "offline fetch returns cached records");
    ctx.expect_eq(mock.calls.size(), std::size_t{2}, "offline mode makes zero curl calls");

    // Offline miss fails cleanly without invoking curl
    const auto r_miss_off =
        fetch_sparse_package_records(url, "never-cached", cache_root, true, mock);
    ctx.expect(!r_miss_off.has_value(), "offline cache miss returns error");
    ctx.expect_eq(mock.calls.size(), std::size_t{2}, "offline cache miss makes zero curl calls");

    // 4. Last-Modified fallback when ETag is absent
    mock.replies.push_back(MockHttpReply{
        0,
        "HTTP/1.1 200 OK\r\nLast-Modified: Wed, 21 Oct 2025 07:28:00 GMT\r\n\r\n",
        body,
        {},
    });
    mock.replies.push_back(MockHttpReply{0, "HTTP/1.1 304 Not Modified\r\n\r\n", "", {}});
    ctx.expect(fetch_sparse_package_records(url, "lm-pkg", cache_root, false, mock).has_value(),
               "Last-Modified 200 fetch succeeds");
    ctx.expect(fetch_sparse_package_records(url, "lm-pkg", cache_root, false, mock).has_value(),
               "Last-Modified 304 fetch succeeds");
    ctx.expect(has_header(mock.calls.back(), "If-Modified-Since: Wed, 21 Oct 2025 07:28:00 GMT"),
               "If-Modified-Since header sent when ETag absent");

    // 5. 404 Not Found returns empty vector cleanly
    mock.replies.push_back(MockHttpReply{0, "HTTP/1.1 404 Not Found\r\n\r\n", "", {}});
    const auto r404 = fetch_sparse_package_records(url, "no-such-pkg", cache_root, false, mock);
    ctx.expect(r404.has_value() && r404->empty(), "HTTP 404 returns empty vector");

    // 6. 500 Internal Server Error surfaces contextual error
    mock.replies.push_back(MockHttpReply{0, "HTTP/1.1 500 Internal Server Error\r\n\r\n", "", {}});
    const auto r500 = fetch_sparse_package_records(url, "broken-pkg", cache_root, false, mock);
    ctx.expect(!r500.has_value() && r500.error().contains("500"),
               "HTTP 500 returns error mentioning status 500");

    // 7. Corrupt local cache file triggers clean unconditional refetch
    if (cache_path) {
        ctx.expect(argo::fs::write_text_file(*cache_path, "CORRUPT-CACHE").has_value(),
                   "corrupt sparse cache file");
        mock.replies.push_back(MockHttpReply{
            0,
            "HTTP/1.1 200 OK\r\nETag: \"v2-repaired\"\r\n\r\n",
            body,
            {},
        });
        const auto repaired =
            fetch_sparse_package_records(url, "argo-demo", cache_root, false, mock);
        ctx.expect(repaired.has_value() && repaired->size() == 1,
                   "corrupt cache triggers clean unconditional refetch");
        ctx.expect(!has_header(mock.calls.back(), "If-None-Match: \"v1-etag\""),
                   "corrupt cache does not send stale If-None-Match");
    }

    // 8. fetch_sparse_config online + offline cache round-trip
    mock.replies.push_back(MockHttpReply{
        0,
        "",
        R"({"dl":"https://dl.example.org/{crate}-{version}.tar.gz","api":"https://api.example.org"})",
        {},
    });
    const auto cfg_online = fetch_sparse_config(url, cache_root, false, mock);
    ctx.expect(cfg_online.has_value() &&
                   cfg_online->dl == "https://dl.example.org/{crate}-{version}.tar.gz" &&
                   cfg_online->api == "https://api.example.org",
               "fetch_sparse_config online parses dl & api");

    const std::size_t calls_before_off_cfg = mock.calls.size();
    const auto cfg_offline = fetch_sparse_config(url, cache_root, true, mock);
    ctx.expect(cfg_offline.has_value() && *cfg_offline == *cfg_online,
               "fetch_sparse_config offline serves cached config");
    ctx.expect_eq(mock.calls.size(), calls_before_off_cfg,
                  "offline fetch_sparse_config invokes zero curl calls");
}

void test_e2e_sparse_file_pubgrub_and_verified_tarball_fetch(argo::test::Context& ctx) {
    const auto tmp = argo::test::TempDir::create("sparse-file-e2e");
    ctx.expect(tmp.has_value(), "created temp dir");
    if (!tmp) {
        return;
    }

    NativeProcessRunner runner;
    const auto index_dir = tmp->path() / "sparse_index";
    const auto dl_dir = tmp->path() / "tarballs";
    const auto cache_root = tmp->path() / "cache";
    ctx.expect(argo::fs::create_directories(index_dir).has_value(), "mkdir sparse_index");
    ctx.expect(argo::fs::create_directories(dl_dir).has_value(), "mkdir tarballs");

    // Helper: create a real C++23 module package dir and pack a deterministic .tar.gz.
    const auto pack_pkg = [&ctx, &tmp, &dl_dir,
                           &runner](std::string_view name, std::string_view vers,
                                    std::string_view module_src) -> std::string {
        const auto pkg_dir = tmp->path() / "src_pkgs" / std::format("{}-{}", name, vers);
        ctx.expect(argo::fs::create_directories(pkg_dir / "src").has_value(), "mkdir pkg src");
        ctx.expect(argo::fs::write_text_file(
                       pkg_dir / "Argo.toml",
                       std::format("[package]\nname = \"{}\"\nversion = \"{}\"\n", name, vers))
                       .has_value(),
                   "write pkg Argo.toml");
        ctx.expect(argo::fs::write_text_file(pkg_dir / "src" / "lib.cppm", module_src).has_value(),
                   "write pkg lib.cppm");
        const auto tar_out = dl_dir / std::format("{}-{}.tar.gz", name, vers);
        const auto packed = pack_deterministic_tarball(pkg_dir, name, vers, tar_out, runner);
        ctx.expect(packed.has_value(), "pack deterministic tarball");
        return packed ? packed->sha256_hex : std::string{};
    };

    const std::string sha_core_100 = pack_pkg(
        "math-core", "1.0.0", "export module math_core;\nexport int base() { return 10; }\n");
    const std::string sha_core_110 = pack_pkg(
        "math-core", "1.1.0", "export module math_core;\nexport int base() { return 11; }\n");
    const std::string sha_core_120 = pack_pkg(
        "math-core", "1.2.0", "export module math_core;\nexport int base() { return 12; }\n");
    const std::string sha_extra_200 =
        pack_pkg("math-extra", "2.0.0",
                 "export module math_extra;\nimport math_core;\nexport int doubled() { return "
                 "base() * 2; }\n");

    // Write sparse index config.json (NO git repo at all!).
    const std::string cfg_json = std::format(
        R"({{"dl":"file://{}/{{crate}}-{{version}}.tar.gz","api":""}})", dl_dir.generic_string());
    ctx.expect(argo::fs::write_text_file(index_dir / "config.json", cfg_json).has_value(),
               "write sparse config.json");

    // Write sharded JSON Lines metadata for `math-core` (1.2.0 yanked!) and `math-extra`.
    const std::vector<RegistryVersionRecord> core_recs = {
        RegistryVersionRecord{"math-core",
                              "1.0.0",
                              "Core math",
                              "MIT",
                              sha_core_100,
                              "",
                              "",
                              RegistrySourceKind::Tarball,
                              {},
                              false},
        RegistryVersionRecord{"math-core",
                              "1.1.0",
                              "Core math",
                              "MIT",
                              sha_core_110,
                              "",
                              "",
                              RegistrySourceKind::Tarball,
                              {},
                              false},
        RegistryVersionRecord{"math-core",
                              "1.2.0",
                              "Core math (yanked)",
                              "MIT",
                              sha_core_120,
                              "",
                              "",
                              RegistrySourceKind::Tarball,
                              {},
                              true},
    };
    const std::vector<RegistryVersionRecord> extra_recs = {
        RegistryVersionRecord{
            "math-extra",
            "2.0.0",
            "Extra math helpers",
            "MIT",
            sha_extra_200,
            "",
            "",
            RegistrySourceKind::Tarball,
            {RegistryDep{"math-core", "^1.0.0", "normal", ""}},
            false,
        },
    };

    const auto core_rel = index_relative_path("math-core");
    const auto extra_rel = index_relative_path("math-extra");
    ctx.expect(core_rel.has_value() && extra_rel.has_value(), "sharded relative paths valid");
    ctx.expect(argo::fs::create_directories((index_dir / *core_rel).parent_path()).has_value(),
               "mkdir core shard dir");
    ctx.expect(argo::fs::write_text_file(index_dir / *core_rel, serialize_index_lines(core_recs))
                   .has_value(),
               "write math-core shard");
    ctx.expect(argo::fs::write_text_file(index_dir / *extra_rel, serialize_index_lines(extra_recs))
                   .has_value(),
               "write math-extra shard");

    const std::string sparse_url = "sparse+file://" + index_dir.generic_string() + "/";

    // 1. Verify config fetch directly from sparse+file:// (and RFC 8089 triple-slash on Windows)
    const auto cfg = fetch_sparse_config(sparse_url, cache_root, false, runner);
    ctx.expect(cfg.has_value() && cfg->dl.contains("{crate}-{version}.tar.gz"),
               "sparse+file:// config.json loaded");
    {
        const std::string generic_idx = index_dir.generic_string();
        const std::string triple_slash_url =
            generic_idx.starts_with('/') ? ("sparse+file://" + generic_idx + "/")
                                         : ("sparse+file:///" + generic_idx + "/");
        const auto cfg3 = fetch_sparse_config(triple_slash_url, cache_root, false, runner);
        ctx.expect(cfg3.has_value() && cfg3->dl == cfg->dl,
                   "RFC 8089 triple-slash sparse+file:///C:/... config.json loads cleanly");
        const auto recs3 =
            fetch_sparse_package_records(triple_slash_url, "math-core", cache_root, false, runner);
        ctx.expect(recs3.has_value() && recs3->size() == 3,
                   "RFC 8089 triple-slash sparse+file:///C:/... shard records load cleanly");
    }

    // 2. Run REAL PubGrub dependency resolution via SparseRegistryDependencyProvider
    SparseRegistryDependencyProvider provider(sparse_url, cache_root, false, runner);
    const auto root_ver = parse_version("0.1.0");
    const auto req_extra = parse_version_req("^2.0.0");
    ctx.expect(root_ver.has_value() && req_extra.has_value(), "parsed root semver");
    provider.set_local_dependencies("my-app", *root_ver,
                                    {Dependency{"math-extra", req_extra->to_version_set()}});

    const auto solved = solve_pubgrub("my-app", *root_ver, provider);
    ctx.expect(solved.has_value(), "PubGrub solve over sparse+file:// succeeded");
    if (!solved) {
        return;
    }

    ctx.expect_eq(solved->packages.at("math-extra").to_string(), std::string("2.0.0"),
                  "resolved math-extra 2.0.0");
    ctx.expect_eq(solved->packages.at("math-core").to_string(), std::string("1.1.0"),
                  "resolved math-core 1.1.0 (skipped yanked 1.2.0)");

    // 3. Fetch & SHA-256 verify + extract BOTH resolved packages!
    const auto core_rec = provider.get_record("math-core", solved->packages.at("math-core"));
    const auto extra_rec = provider.get_record("math-extra", solved->packages.at("math-extra"));
    ctx.expect(core_rec.has_value() && extra_rec.has_value(), "retrieved resolved records");

    if (core_rec && extra_rec) {
        const auto core_dir =
            fetch_sparse_package(sparse_url, *core_rec, cache_root, false, runner);
        const auto extra_dir =
            fetch_sparse_package(sparse_url, *extra_rec, cache_root, false, runner);
        ctx.expect(core_dir.has_value(), "fetched & verified math-core tarball");
        ctx.expect(extra_dir.has_value(), "fetched & verified math-extra tarball");

        if (core_dir && extra_dir) {
            ctx.expect(argo::fs::read_text_file(*core_dir / "src" / "lib.cppm")
                           .value_or("")
                           .contains("return 11"),
                       "extracted math-core 1.1.0 source verified");
            ctx.expect(argo::fs::read_text_file(*extra_dir / "src" / "lib.cppm")
                           .value_or("")
                           .contains("base() * 2"),
                       "extracted math-extra 2.0.0 source verified");
        }

        // 4. Adversarial: tampered SHA-256 checksum rejected!
        RegistryVersionRecord tampered = *core_rec;
        tampered.vers = "1.0.0";
        tampered.cksum = std::string(64, 'f');
        const auto bad_fetch =
            fetch_sparse_package(sparse_url, tampered, cache_root, false, runner);
        ctx.expect(!bad_fetch.has_value() && bad_fetch.error().contains("SHA-256"),
                   "tampered SHA-256 rejected by fetch_sparse_package");
    }
}

void test_sparse_registry_prerelease_gating(argo::test::Context& ctx) {
    const auto tmp = argo::test::TempDir::create("sparse-prerelease");
    ctx.expect(tmp.has_value(), "created temp dir");
    if (!tmp) {
        return;
    }

    NativeProcessRunner runner;
    const auto index_dir = tmp->path() / "sparse_index";
    const auto cache_root = tmp->path() / "cache";
    ctx.expect(argo::fs::create_directories(index_dir).has_value(), "mkdir sparse_index");

    const std::string dummy_sha = argo::sha256::sha256_hex("dummy-prerelease-tarball");
    const std::vector<RegistryVersionRecord> lib_recs = {
        RegistryVersionRecord{"pre-lib", "1.2.3", "Stable", "MIT", dummy_sha, "", "",
                              RegistrySourceKind::Tarball, {}, false},
        RegistryVersionRecord{"pre-lib", "1.3.0-alpha", "Prerelease", "MIT", dummy_sha, "", "",
                              RegistrySourceKind::Tarball, {}, false},
    };
    const std::vector<RegistryVersionRecord> mid_recs = {
        RegistryVersionRecord{"pre-mid",
                              "1.0.0",
                              "Consumer",
                              "MIT",
                              dummy_sha,
                              "",
                              "",
                              RegistrySourceKind::Tarball,
                              {RegistryDep{"pre-lib", "^1.2.3", "normal", ""}},
                              false},
    };
    const std::vector<RegistryVersionRecord> only_recs = {
        RegistryVersionRecord{"pre-only", "1.3.0-alpha", "Prerelease only", "MIT", dummy_sha, "",
                              "", RegistrySourceKind::Tarball, {}, false},
    };

    const auto write_shard = [&ctx, &index_dir](std::string_view pkg,
                                                std::span<const RegistryVersionRecord> recs) {
        const auto rel = index_relative_path(pkg);
        ctx.expect(rel.has_value(), "valid shard path");
        if (!rel) {
            return;
        }
        ctx.expect(argo::fs::create_directories((index_dir / *rel).parent_path()).has_value(),
                   "mkdir shard dir");
        ctx.expect(
            argo::fs::write_text_file(index_dir / *rel, serialize_index_lines(recs)).has_value(),
            "write shard");
    };

    write_shard("pre-lib", lib_recs);
    write_shard("pre-mid", mid_recs);
    write_shard("pre-only", only_recs);

    const std::string sparse_url = "sparse+file://" + index_dir.generic_string() + "/";
    const auto solve_direct = [&sparse_url, &cache_root, &runner](std::string_view pkg,
                                                                  std::string_view req_str) {
        SparseRegistryDependencyProvider provider(sparse_url, cache_root, false, runner);
        const auto root_v = *parse_version("0.1.0");
        const auto req = *parse_version_req(req_str);
        provider.set_local_dependencies(
            "root", root_v,
            {Dependency{std::string(pkg), provider.requirement_to_version_set(pkg, req)}});
        return solve_pubgrub("root", root_v, provider);
    };

    // 1. ^1.2.3 -> 1.2.3 (NOT 1.3.0-alpha)
    {
        const auto sol = solve_direct("pre-lib", "^1.2.3");
        ctx.expect(sol.has_value(), "sparse ^1.2.3 solves");
        if (sol) {
            ctx.expect_eq(sol->packages.at("pre-lib").to_string(), std::string("1.2.3"),
                          "sparse ^1.2.3 selects 1.2.3, not 1.3.0-alpha");
        }
    }

    // 2. * -> 1.2.3 (NOT 1.3.0-alpha)
    {
        const auto sol = solve_direct("pre-lib", "*");
        ctx.expect(sol.has_value(), "sparse * solves");
        if (sol) {
            ctx.expect_eq(sol->packages.at("pre-lib").to_string(), std::string("1.2.3"),
                          "sparse * selects 1.2.3, not 1.3.0-alpha");
        }
    }

    // 3. ^1.3.0-alpha -> 1.3.0-alpha
    {
        const auto sol = solve_direct("pre-lib", "^1.3.0-alpha");
        ctx.expect(sol.has_value(), "sparse ^1.3.0-alpha solves");
        if (sol) {
            ctx.expect_eq(sol->packages.at("pre-lib").to_string(), std::string("1.3.0-alpha"),
                          "sparse ^1.3.0-alpha selects 1.3.0-alpha");
        }
    }

    // 4. Transitive dep ^1.2.3 -> 1.2.3 (NOT 1.3.0-alpha)
    {
        const auto sol = solve_direct("pre-mid", "^1.0.0");
        ctx.expect(sol.has_value(), "sparse transitive ^1.2.3 solves");
        if (sol) {
            ctx.expect_eq(sol->packages.at("pre-lib").to_string(), std::string("1.2.3"),
                          "sparse transitive ^1.2.3 selects 1.2.3, not 1.3.0-alpha");
        }
    }

    // 5. Only 1.3.0-alpha available + ^1.2.3 -> FAILS cleanly!
    {
        const auto sol = solve_direct("pre-only", "^1.2.3");
        ctx.expect(!sol.has_value(), "sparse ^1.2.3 fails cleanly when only 1.3.0-alpha exists");
    }
}

} // namespace

int main() {
    argo::test::Context ctx;
    test_url_helpers(ctx);
    test_http_header_parser_redirects_and_case(ctx);
    test_cache_framing_round_trip_and_corruption(ctx);
    test_mocked_http_200_304_offline_and_errors(ctx);
    test_e2e_sparse_file_pubgrub_and_verified_tarball_fetch(ctx);
    test_sparse_registry_prerelease_gating(ctx);
    return ctx.summary();
}
