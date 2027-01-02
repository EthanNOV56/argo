export module argo.sparse_registry;

import std;
import argo.fs;
import argo.json;
import argo.process;
import argo.sha256;
import argo.semver;
import argo.registry;
import argo.pubgrub;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.sparse_registry`)
// Cargo-compatible Sparse Registry protocol (`sparse+https://`,
// `sparse+http://`, `sparse+file://`):
// - Zero-git sharded metadata fetches over HTTP(S) via `curl` with
//   `If-None-Match` / `If-Modified-Since` conditional revalidation (`304`).
// - Multi-hop HTTP redirect response header parser (takes the final response
//   block and parses case-insensitive `ETag` and `Last-Modified`).
// - Versioned binary-framed atomic local cache
//   `<cache_root>/registry/index/sparse-<url_hash16>/<sharded_path>.cache`.
// - Direct filesystem fast path for `sparse+file://` and offline cache-only
//   enforcement.
// - PubGrub `DependencyProvider` directly backed by sparse metadata lookups.
// ---------------------------------------------------------------------------

export namespace argo::sparse_registry {

// Returns true iff `url` begins with `sparse+https://`, `sparse+http://`, or
// `sparse+file://`.
[[nodiscard]] bool is_sparse_registry_url(std::string_view url) noexcept;

// Strips the leading `sparse+` scheme prefix if present.
[[nodiscard]] std::string_view strip_sparse_prefix(std::string_view url) noexcept;

// Normalizes a sparse registry URL to always end with `'/'`.
[[nodiscard]] std::string normalize_sparse_url(std::string_view url);

struct HttpResponseHeaders {
    int status_code = 0;
    std::string etag = {};
    std::string last_modified = {};

    [[nodiscard]] bool operator==(const HttpResponseHeaders& other) const noexcept = default;
};

// Parses raw HTTP response headers (potentially containing multiple response
// blocks from redirect chains such as 301/302/307/308), returning the status
// code, `ETag`, and `Last-Modified` from the LAST response block.
[[nodiscard]] std::expected<HttpResponseHeaders, std::string>
parse_http_headers(std::string_view raw_headers);

struct SparseCacheEntry {
    std::string etag = {};
    std::string last_modified = {};
    std::string payload = {};

    [[nodiscard]] bool operator==(const SparseCacheEntry& other) const noexcept = default;
};

// Encodes/decodes the versioned binary-framed sparse cache payload.
[[nodiscard]] std::string encode_sparse_cache(const SparseCacheEntry& entry);
[[nodiscard]] std::expected<SparseCacheEntry, std::string>
decode_sparse_cache(std::string_view bytes);

// Reads and decodes a sparse cache file; returns `std::nullopt` if absent or
// `std::unexpected` if the file is unreadable or corrupt.
[[nodiscard]] std::expected<std::optional<SparseCacheEntry>, std::string>
read_sparse_cache(const std::filesystem::path& cache_path);

// Atomically writes a binary-framed sparse cache file (creating parent dirs).
[[nodiscard]] std::expected<void, std::string>
write_sparse_cache_atomic(const std::filesystem::path& cache_path, const SparseCacheEntry& entry);

// Returns `<cache_root>/registry/index/sparse-<url_hash16>`.
[[nodiscard]] std::filesystem::path sparse_cache_dir(std::string_view sparse_url,
                                                     const std::filesystem::path& cache_root);

// Returns `<cache_root>/registry/index/sparse-<url_hash16>/<sharded_path>.cache`.
[[nodiscard]] std::expected<std::filesystem::path, std::string>
sparse_package_cache_path(std::string_view sparse_url, std::string_view pkg_name,
                          const std::filesystem::path& cache_root);

// Fetches `config.json` from a sparse registry (`sparse+file://` reads directly
// from disk; `sparse+http(s)://` uses `curl -fsSL` with local caching and
// honors `offline`).
[[nodiscard]] std::expected<argo::registry::RegistryConfig, std::string>
fetch_sparse_config(std::string_view sparse_url, const std::filesystem::path& cache_root,
                    bool offline, argo::process::ProcessRunner& runner);

// Fetches sharded JSON Lines package records from a sparse registry.
// - `sparse+file://`: reads `<dir>/<sharded_path>` directly (zero git/curl).
// - `sparse+http(s)://`: sends conditional `If-None-Match` / `If-Modified-Since`
//   via `curl -sS -L -D <hdr_tmp> -o <body_tmp>` (explicit argv, zero shell),
//   reuses cache on `304 Not Modified`, updates cache atomically on `200 OK`,
//   returns empty vector on `404`/`410`, and reads cache-only when `offline`.
[[nodiscard]] std::expected<std::vector<argo::registry::RegistryVersionRecord>, std::string>
fetch_sparse_package_records(std::string_view sparse_url, std::string_view pkg_name,
                             const std::filesystem::path& cache_root, bool offline,
                             argo::process::ProcessRunner& runner);

// Downloads (or copies for `file://`) and extracts a resolved sparse registry
// package tarball with full SHA-256 verification and tar security checks via
// `argo::registry::extract_verified_tarball`.
[[nodiscard]] std::expected<std::filesystem::path, std::string> fetch_sparse_package(
    std::string_view sparse_url, const argo::registry::RegistryVersionRecord& record,
    const std::filesystem::path& cache_root, bool offline, argo::process::ProcessRunner& runner);

// PubGrub `DependencyProvider` backed directly by `fetch_sparse_package_records`.
class SparseRegistryDependencyProvider final : public argo::pubgrub::DependencyProvider {
  public:
    SparseRegistryDependencyProvider(std::string sparse_url, std::filesystem::path cache_root,
                                     bool offline, argo::process::ProcessRunner& runner);

    // Registers an in-memory dependency list for a local/root `(package, version)` pair.
    void set_local_dependencies(std::string package, argo::semver::Version version,
                                std::vector<argo::pubgrub::Dependency> deps);

    // Converts `req` into a PubGrub `VersionSet` for `package`, preserving Cargo's
    // pre-release gating semantics against all published versions of `package`.
    [[nodiscard]] argo::semver::VersionSet
    requirement_to_version_set(std::string_view package, const argo::semver::VersionReq& req);

    [[nodiscard]] std::expected<std::vector<argo::pubgrub::PackageSummary>, std::string>
    list_versions(std::string_view package) override;

    [[nodiscard]] std::expected<std::vector<argo::pubgrub::Dependency>, std::string>
    dependencies(std::string_view package, const argo::semver::Version& version) override;

    // Retrieves the parsed `RegistryVersionRecord` for a resolved `(package, version)`.
    [[nodiscard]] std::expected<argo::registry::RegistryVersionRecord, std::string>
    get_record(std::string_view package, const argo::semver::Version& version);

  private:
    [[nodiscard]] std::expected<const std::vector<argo::registry::RegistryVersionRecord>*,
                                std::string>
    load_records(std::string_view package);

    std::string sparse_url_;
    std::filesystem::path cache_root_;
    bool offline_ = false;
    argo::process::ProcessRunner* runner_ = nullptr;
    std::map<std::string, std::vector<argo::registry::RegistryVersionRecord>, std::less<>> cache_;
    std::map<std::pair<std::string, argo::semver::Version>, std::vector<argo::pubgrub::Dependency>>
        local_deps_;
};

} // namespace argo::sparse_registry

// ---------------------------------------------------------------------------
// Implementation
// ---------------------------------------------------------------------------

namespace argo::sparse_registry {

namespace {

constexpr std::string_view kCacheMagic = "ARGOSPC1";
constexpr std::string_view kUserAgent = "argo/0.1.0";

struct TempFileGuard {
    std::filesystem::path path;
    bool active = true;

    ~TempFileGuard() {
        if (active && !path.empty()) {
            std::error_code ec;
            std::filesystem::remove(path, ec);
        }
    }

    TempFileGuard(const TempFileGuard&) = delete;
    TempFileGuard& operator=(const TempFileGuard&) = delete;

    explicit TempFileGuard(std::filesystem::path p) noexcept : path(std::move(p)) {}

    void release() noexcept {
        active = false;
    }
};

[[nodiscard]] std::filesystem::path unique_sibling_tmp(const std::filesystem::path& base,
                                                       std::string_view tag) {
    static std::atomic<std::uint64_t> counter{0};
    const auto id = counter.fetch_add(1, std::memory_order_relaxed);
    const auto tid = std::hash<std::thread::id>{}(std::this_thread::get_id());
    auto p = base;
    p += std::format(".{}-{}-{:x}", tag, id, tid);
    return p;
}

[[nodiscard]] std::string to_lower_ascii(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (const char ch : sv) {
        if (ch >= 'A' && ch <= 'Z') {
            out.push_back(static_cast<char>(ch - 'A' + 'a'));
        } else {
            out.push_back(ch);
        }
    }
    return out;
}

[[nodiscard]] std::string_view trim_ows(std::string_view sv) noexcept {
    while (!sv.empty() &&
           (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r' || sv.front() == '\n')) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() &&
           (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r' || sv.back() == '\n')) {
        sv.remove_suffix(1);
    }
    return sv;
}

[[nodiscard]] bool starts_with_http_prefix(std::string_view line) noexcept {
    if (line.size() < 5) {
        return false;
    }
    return (line[0] == 'H' || line[0] == 'h') && (line[1] == 'T' || line[1] == 't') &&
           (line[2] == 'T' || line[2] == 't') && (line[3] == 'P' || line[3] == 'p') &&
           line[4] == '/';
}

[[nodiscard]] std::optional<int> parse_http_status_line(std::string_view line) noexcept {
    if (!starts_with_http_prefix(line)) {
        return std::nullopt;
    }
    const auto sp = line.find_first_of(" \t");
    if (sp == std::string_view::npos) {
        return std::nullopt;
    }
    std::size_t pos = sp;
    while (pos < line.size() && (line[pos] == ' ' || line[pos] == '\t')) {
        ++pos;
    }
    if (pos + 3 > line.size()) {
        return std::nullopt;
    }
    int code = 0;
    for (std::size_t i = 0; i < 3; ++i) {
        const char ch = line[pos + i];
        if (ch < '0' || ch > '9') {
            return std::nullopt;
        }
        code = code * 10 + static_cast<int>(ch - '0');
    }
    if (pos + 3 < line.size() && line[pos + 3] != ' ' && line[pos + 3] != '\t') {
        return std::nullopt;
    }
    if (code < 100 || code > 599) {
        return std::nullopt;
    }
    return code;
}

void append_u32_le(std::string& out, std::uint32_t value) {
    out.push_back(static_cast<char>(value & 0xffu));
    out.push_back(static_cast<char>((value >> 8u) & 0xffu));
    out.push_back(static_cast<char>((value >> 16u) & 0xffu));
    out.push_back(static_cast<char>((value >> 24u) & 0xffu));
}

[[nodiscard]] std::optional<std::uint32_t> read_u32_le(std::string_view bytes,
                                                       std::size_t& pos) noexcept {
    if (bytes.size() - pos < 4) {
        return std::nullopt;
    }
    const auto b0 = static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[pos]));
    const auto b1 = static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[pos + 1]));
    const auto b2 = static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[pos + 2]));
    const auto b3 = static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[pos + 3]));
    pos += 4;
    return b0 | (b1 << 8u) | (b2 << 16u) | (b3 << 24u);
}

[[nodiscard]] std::optional<std::string> read_len_prefixed(std::string_view bytes,
                                                           std::size_t& pos) {
    const auto len = read_u32_le(bytes, pos);
    if (!len.has_value()) {
        return std::nullopt;
    }
    const auto n = static_cast<std::size_t>(*len);
    if (bytes.size() - pos < n) {
        return std::nullopt;
    }
    std::string out(bytes.substr(pos, n));
    pos += n;
    return out;
}

[[nodiscard]] std::expected<argo::registry::RegistryConfig, std::string>
parse_registry_config_json(std::string_view raw, std::string_view origin) {
    auto parsed = argo::json::parse_json(raw);
    if (!parsed) {
        return std::unexpected(
            std::format("invalid sparse registry config '{}': {}", origin, parsed.error()));
    }
    if (!parsed->is_object()) {
        return std::unexpected(
            std::format("sparse registry config '{}' must be a JSON object", origin));
    }

    argo::registry::RegistryConfig cfg;
    if (const auto* dl_v = parsed->find("dl"); dl_v != nullptr && !dl_v->is_null()) {
        if (!dl_v->is_string()) {
            return std::unexpected("sparse registry config field 'dl' must be a string");
        }
        cfg.dl = *dl_v->as_string();
    }
    if (const auto* api_v = parsed->find("api"); api_v != nullptr && !api_v->is_null()) {
        if (!api_v->is_string()) {
            return std::unexpected("sparse registry config field 'api' must be a string");
        }
        cfg.api = *api_v->as_string();
    }
    return cfg;
}

[[nodiscard]] bool is_safe_pkg_token(std::string_view token) noexcept {
    if (token.empty() || token == "." || token == "..") {
        return false;
    }
    for (const char ch : token) {
        const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                        (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' || ch == '.' ||
                        ch == '+';
        if (!ok) {
            return false;
        }
    }
    return token.find("..") == std::string_view::npos;
}

[[nodiscard]] std::string_view strip_sha256_prefix(std::string_view cksum) noexcept {
    if (cksum.starts_with("sha256:")) {
        cksum.remove_prefix(7);
    }
    return cksum;
}

[[nodiscard]] std::string replace_all(std::string text, std::string_view from,
                                      std::string_view to) {
    if (from.empty()) {
        return text;
    }
    std::size_t pos = 0;
    while ((pos = text.find(from, pos)) != std::string::npos) {
        text.replace(pos, from.size(), to);
        pos += to.size();
    }
    return text;
}

[[nodiscard]] std::filesystem::path file_url_to_dir(std::string_view base_url) {
    return argo::registry::file_url_to_path(base_url);
}

void rename_with_retry(const std::filesystem::path& from, const std::filesystem::path& to,
                       std::error_code& ec) noexcept {
    std::filesystem::rename(from, to, ec);
#ifdef _WIN32
    constexpr std::array<int, 5> kBackoffMs = {20, 40, 80, 160, 320};
    for (const int delay_ms : kBackoffMs) {
        if (!ec) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(delay_ms));
        ec.clear();
        std::filesystem::rename(from, to, ec);
    }
#endif
}

} // namespace

bool is_sparse_registry_url(std::string_view url) noexcept {
    return url.starts_with("sparse+https://") || url.starts_with("sparse+http://") ||
           url.starts_with("sparse+file://");
}

std::string_view strip_sparse_prefix(std::string_view url) noexcept {
    if (url.starts_with("sparse+")) {
        url.remove_prefix(7);
    }
    return url;
}

std::string normalize_sparse_url(std::string_view url) {
    std::string out(url);
    if (!out.empty() && out.back() != '/') {
        out.push_back('/');
    }
    return out;
}

std::expected<HttpResponseHeaders, std::string> parse_http_headers(std::string_view raw_headers) {
    HttpResponseHeaders current;
    bool found_status = false;
    bool in_headers = false;

    std::size_t pos = 0;
    while (pos <= raw_headers.size()) {
        const auto nl = raw_headers.find('\n', pos);
        std::string_view line = (nl == std::string_view::npos) ? raw_headers.substr(pos)
                                                               : raw_headers.substr(pos, nl - pos);
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }

        if (const auto status = parse_http_status_line(line); status.has_value()) {
            // Each new HTTP/ status line begins a new response block (redirect hop or
            // final response); resetting ensures we keep ONLY the final response block.
            current = HttpResponseHeaders{*status, {}, {}};
            found_status = true;
            in_headers = true;
        } else if (line.empty()) {
            in_headers = false;
        } else if (in_headers) {
            const auto colon = line.find(':');
            if (colon != std::string_view::npos) {
                const std::string key = to_lower_ascii(trim_ows(line.substr(0, colon)));
                const std::string_view val = trim_ows(line.substr(colon + 1));
                if (key == "etag") {
                    current.etag = std::string(val);
                } else if (key == "last-modified") {
                    current.last_modified = std::string(val);
                }
            }
        }

        if (nl == std::string_view::npos) {
            break;
        }
        pos = nl + 1;
    }

    if (!found_status) {
        return std::unexpected("no valid HTTP status line found in response headers");
    }
    return current;
}

std::string encode_sparse_cache(const SparseCacheEntry& entry) {
    std::string out;
    out.reserve(kCacheMagic.size() + 12 + entry.etag.size() + entry.last_modified.size() +
                entry.payload.size());
    out.append(kCacheMagic);
    append_u32_le(out, static_cast<std::uint32_t>(entry.etag.size()));
    out.append(entry.etag);
    append_u32_le(out, static_cast<std::uint32_t>(entry.last_modified.size()));
    out.append(entry.last_modified);
    append_u32_le(out, static_cast<std::uint32_t>(entry.payload.size()));
    out.append(entry.payload);
    return out;
}

std::expected<SparseCacheEntry, std::string> decode_sparse_cache(std::string_view bytes) {
    if (bytes.size() < kCacheMagic.size() + 12 ||
        bytes.substr(0, kCacheMagic.size()) != kCacheMagic) {
        return std::unexpected("invalid or truncated sparse cache header magic");
    }

    std::size_t pos = kCacheMagic.size();
    auto etag = read_len_prefixed(bytes, pos);
    if (!etag) {
        return std::unexpected("truncated sparse cache ETag field");
    }
    auto last_mod = read_len_prefixed(bytes, pos);
    if (!last_mod) {
        return std::unexpected("truncated sparse cache Last-Modified field");
    }
    auto payload = read_len_prefixed(bytes, pos);
    if (!payload) {
        return std::unexpected("truncated sparse cache payload field");
    }
    if (pos != bytes.size()) {
        return std::unexpected("unexpected trailing bytes in sparse cache file");
    }

    return SparseCacheEntry{std::move(*etag), std::move(*last_mod), std::move(*payload)};
}

std::expected<std::optional<SparseCacheEntry>, std::string>
read_sparse_cache(const std::filesystem::path& cache_path) {
    const auto ex = argo::fs::exists(cache_path);
    if (!ex) {
        return std::unexpected(ex.error());
    }
    if (!*ex) {
        return std::optional<SparseCacheEntry>{std::nullopt};
    }
    const auto raw = argo::fs::read_text_file(cache_path);
    if (!raw) {
        return std::unexpected(raw.error());
    }
    auto decoded = decode_sparse_cache(*raw);
    if (!decoded) {
        return std::unexpected(decoded.error());
    }
    return std::optional<SparseCacheEntry>{std::move(*decoded)};
}

std::expected<void, std::string> write_sparse_cache_atomic(const std::filesystem::path& cache_path,
                                                           const SparseCacheEntry& entry) {
    if (const auto parent = cache_path.parent_path(); !parent.empty()) {
        if (auto mk = argo::fs::create_directories(parent); !mk) {
            return std::unexpected(mk.error());
        }
    }
    return argo::fs::write_text_file_atomic(cache_path, encode_sparse_cache(entry));
}

std::filesystem::path sparse_cache_dir(std::string_view sparse_url,
                                       const std::filesystem::path& cache_root) {
    const std::string norm = normalize_sparse_url(sparse_url);
    const std::string hash16 = argo::sha256::sha256_hex(norm).substr(0, 16);
    return cache_root / "registry" / "index" / ("sparse-" + hash16);
}

std::expected<std::filesystem::path, std::string>
sparse_package_cache_path(std::string_view sparse_url, std::string_view pkg_name,
                          const std::filesystem::path& cache_root) {
    const auto rel = argo::registry::index_relative_path(pkg_name);
    if (!rel) {
        return std::unexpected(rel.error());
    }
    auto path = sparse_cache_dir(sparse_url, cache_root) / *rel;
    path += ".cache";
    return path;
}

std::expected<argo::registry::RegistryConfig, std::string>
fetch_sparse_config(std::string_view sparse_url, const std::filesystem::path& cache_root,
                    bool offline, argo::process::ProcessRunner& runner) {
    if (!is_sparse_registry_url(sparse_url)) {
        return std::unexpected(std::format("not a valid sparse registry URL: '{}'", sparse_url));
    }

    const std::string norm_sparse = normalize_sparse_url(sparse_url);
    const std::string_view base_url = strip_sparse_prefix(norm_sparse);
    const auto cache_path = sparse_cache_dir(norm_sparse, cache_root) / "config.json.cache";

    // Fast direct file path for `sparse+file://`.
    if (base_url.starts_with("file://")) {
        const auto cfg_path = file_url_to_dir(base_url) / "config.json";
        const auto raw = argo::fs::read_text_file(cfg_path);
        if (!raw) {
            return std::unexpected(std::format("failed to read sparse registry config '{}': {}",
                                               cfg_path.string(), raw.error()));
        }
        return parse_registry_config_json(*raw, cfg_path.string());
    }

    // `sparse+http(s)://`: inspect local cache first.
    std::optional<SparseCacheEntry> cached;
    if (auto c = read_sparse_cache(cache_path); c.has_value()) {
        cached = std::move(*c);
    }

    if (offline) {
        if (cached.has_value()) {
            return parse_registry_config_json(cached->payload, cache_path.string());
        }
        return std::unexpected(
            std::format("sparse registry config for '{}' not found in offline cache", sparse_url));
    }

    if (auto mk = argo::fs::create_directories(cache_path.parent_path()); !mk) {
        return std::unexpected(mk.error());
    }

    const std::string cfg_url = std::string(base_url) + "config.json";
    const auto body_tmp = unique_sibling_tmp(cache_path, "cfg-body");
    TempFileGuard body_guard(body_tmp);

    argo::process::CommandSpec cmd;
    cmd.args = {
        "curl", "-fsSL",           "-H", std::format("User-Agent: {}", kUserAgent),
        "-o",   body_tmp.string(), "--", cfg_url,
    };
    cmd.capture_output = true;
    cmd.capture_stderr_separately = true;

    const auto res = runner.run(cmd);
    if (!res) {
        return std::unexpected(
            std::format("failed to launch curl for '{}': {}", cfg_url, res.error()));
    }
    if (res->exit_code != 0) {
        const std::string_view detail =
            trim_ows(res->stderr_output.empty() ? res->output : res->stderr_output);
        return std::unexpected(std::format("failed to fetch sparse registry config '{}': curl "
                                           "exited with status {} ({})",
                                           cfg_url, res->exit_code, detail));
    }

    const auto body = argo::fs::read_text_file(body_tmp);
    if (!body) {
        return std::unexpected(
            std::format("failed to read fetched sparse config '{}': {}", cfg_url, body.error()));
    }

    auto parsed = parse_registry_config_json(*body, cfg_url);
    if (!parsed) {
        return std::unexpected(parsed.error());
    }

    if (auto w = write_sparse_cache_atomic(cache_path, SparseCacheEntry{{}, {}, *body}); !w) {
        return std::unexpected(w.error());
    }

    return parsed;
}

std::expected<std::vector<argo::registry::RegistryVersionRecord>, std::string>
fetch_sparse_package_records(std::string_view sparse_url, std::string_view pkg_name,
                             const std::filesystem::path& cache_root, bool offline,
                             argo::process::ProcessRunner& runner) {
    if (!is_sparse_registry_url(sparse_url)) {
        return std::unexpected(std::format("not a valid sparse registry URL: '{}'", sparse_url));
    }

    const auto rel = argo::registry::index_relative_path(pkg_name);
    if (!rel) {
        return std::unexpected(rel.error());
    }

    const std::string norm_sparse = normalize_sparse_url(sparse_url);
    const std::string_view base_url = strip_sparse_prefix(norm_sparse);
    const auto cache_path = sparse_package_cache_path(norm_sparse, pkg_name, cache_root);
    if (!cache_path) {
        return std::unexpected(cache_path.error());
    }

    // Load cached entry if present and valid (corrupt cache files are silently ignored).
    std::optional<SparseCacheEntry> cached;
    if (auto c = read_sparse_cache(*cache_path); c.has_value()) {
        cached = std::move(*c);
    }

    // Direct local filesystem fast path for `sparse+file://` (zero git, zero curl).
    if (base_url.starts_with("file://")) {
        const auto shard_file = file_url_to_dir(base_url) / *rel;
        const auto ex = argo::fs::exists(shard_file);
        if (!ex) {
            return std::unexpected(ex.error());
        }
        if (!*ex) {
            return std::vector<argo::registry::RegistryVersionRecord>{};
        }

        const auto meta = argo::fs::file_meta(shard_file);
        std::string synth_etag;
        if (meta.has_value()) {
            synth_etag = std::format("\"file-{}-{}\"", meta->mtime_ns, meta->size);
            if (cached.has_value() && cached->etag == synth_etag) {
                return argo::registry::parse_index_lines(cached->payload);
            }
        }

        const auto content = argo::fs::read_text_file(shard_file);
        if (!content) {
            return std::unexpected(content.error());
        }
        auto records = argo::registry::parse_index_lines(*content);
        if (!records) {
            return std::unexpected(records.error());
        }

        if (auto w =
                write_sparse_cache_atomic(*cache_path, SparseCacheEntry{synth_etag, {}, *content});
            !w) {
            return std::unexpected(w.error());
        }
        return records;
    }

    // `sparse+http(s)://`: offline mode reads exclusively from local cache.
    if (offline) {
        if (cached.has_value()) {
            return argo::registry::parse_index_lines(cached->payload);
        }
        return std::unexpected(
            std::format("package '{}' not found in offline sparse registry cache for '{}'",
                        pkg_name, sparse_url));
    }

    if (auto mk = argo::fs::create_directories(cache_path->parent_path()); !mk) {
        return std::unexpected(mk.error());
    }

    const auto hdr_tmp = unique_sibling_tmp(*cache_path, "hdr");
    const auto body_tmp = unique_sibling_tmp(*cache_path, "body");
    TempFileGuard hdr_guard(hdr_tmp);
    TempFileGuard body_guard(body_tmp);

    const std::string shard_url = std::string(base_url) + rel->generic_string();

    argo::process::CommandSpec cmd;
    cmd.args = {
        "curl",
        "-sS",
        "-L",
        "-D",
        hdr_tmp.string(),
        "-o",
        body_tmp.string(),
        "-H",
        "Accept: text/plain",
        "-H",
        std::format("User-Agent: {}", kUserAgent),
    };
    if (cached.has_value()) {
        if (!cached->etag.empty()) {
            cmd.args.push_back("-H");
            cmd.args.push_back("If-None-Match: " + cached->etag);
        } else if (!cached->last_modified.empty()) {
            cmd.args.push_back("-H");
            cmd.args.push_back("If-Modified-Since: " + cached->last_modified);
        }
    }
    cmd.args.push_back("--");
    cmd.args.push_back(shard_url);
    cmd.capture_output = true;
    cmd.capture_stderr_separately = true;

    const auto res = runner.run(cmd);
    if (!res) {
        return std::unexpected(
            std::format("failed to launch curl for '{}': {}", shard_url, res.error()));
    }
    if (res->exit_code != 0) {
        const std::string_view detail =
            trim_ows(res->stderr_output.empty() ? res->output : res->stderr_output);
        return std::unexpected(
            std::format("sparse registry request '{}' failed: curl exited with status {} ({})",
                        shard_url, res->exit_code, detail));
    }

    const auto raw_hdrs = argo::fs::read_text_file(hdr_tmp);
    if (!raw_hdrs) {
        return std::unexpected(std::format("failed to read HTTP response headers for '{}': {}",
                                           shard_url, raw_hdrs.error()));
    }

    const auto headers = parse_http_headers(*raw_hdrs);
    if (!headers) {
        return std::unexpected(
            std::format("failed to parse HTTP headers for '{}': {}", shard_url, headers.error()));
    }

    if (headers->status_code == 304) {
        if (!cached.has_value()) {
            return std::unexpected(std::format(
                "sparse registry '{}' returned HTTP 304 without a local cache entry", shard_url));
        }
        return argo::registry::parse_index_lines(cached->payload);
    }

    if (headers->status_code == 404 || headers->status_code == 410) {
        std::error_code rm_ec;
        std::filesystem::remove(*cache_path, rm_ec);
        return std::vector<argo::registry::RegistryVersionRecord>{};
    }

    if (headers->status_code != 200) {
        return std::unexpected(std::format("sparse registry '{}' returned HTTP {} for package '{}'",
                                           shard_url, headers->status_code, pkg_name));
    }

    const auto body = argo::fs::read_text_file(body_tmp);
    if (!body) {
        return std::unexpected(
            std::format("failed to read response body for '{}': {}", shard_url, body.error()));
    }

    auto records = argo::registry::parse_index_lines(*body);
    if (!records) {
        return std::unexpected(records.error());
    }

    if (auto w = write_sparse_cache_atomic(
            *cache_path, SparseCacheEntry{headers->etag, headers->last_modified, *body});
        !w) {
        return std::unexpected(w.error());
    }

    return records;
}

std::expected<std::filesystem::path, std::string> fetch_sparse_package(
    std::string_view sparse_url, const argo::registry::RegistryVersionRecord& record,
    const std::filesystem::path& cache_root, bool offline, argo::process::ProcessRunner& runner) {
    if (!is_sparse_registry_url(sparse_url)) {
        return std::unexpected(std::format("not a valid sparse registry URL: '{}'", sparse_url));
    }
    if (!is_safe_pkg_token(record.name) || !is_safe_pkg_token(record.vers)) {
        return std::unexpected(
            std::format("invalid package/version '{}-{}'", record.name, record.vers));
    }
    const std::string_view expected_cksum = strip_sha256_prefix(record.cksum);
    if (expected_cksum.empty()) {
        return std::unexpected(std::format("sparse registry record '{} {}' is missing SHA-256 "
                                           "checksum",
                                           record.name, record.vers));
    }

    const std::string norm_sparse = normalize_sparse_url(sparse_url);
    const std::string reg_hash = "sparse-" + argo::sha256::sha256_hex(norm_sparse).substr(0, 16);
    const std::string pkg_key = std::format("{}-{}", record.name, record.vers);
    const std::filesystem::path tarball_cache =
        cache_root / "registry" / "cache" / reg_hash / (pkg_key + ".tar.gz");
    const std::filesystem::path src_dir = cache_root / "registry" / "src" / reg_hash / pkg_key;

    const auto cached_tar_exists = argo::fs::exists(tarball_cache);
    if (!cached_tar_exists) {
        return std::unexpected(cached_tar_exists.error());
    }

    if (*cached_tar_exists) {
        const auto actual = argo::sha256::sha256_file(tarball_cache);
        if (!actual) {
            return std::unexpected(actual.error());
        }
        if (*actual != to_lower_ascii(expected_cksum)) {
            return std::unexpected(
                std::format("cached tarball '{}' failed SHA-256 check: expected '{}', got '{}'",
                            tarball_cache.string(), expected_cksum, *actual));
        }
        const auto src_exists = argo::fs::is_directory(src_dir);
        if (!src_exists) {
            return std::unexpected(src_exists.error());
        }
        if (*src_exists) {
            return src_dir;
        }
        return argo::registry::extract_verified_tarball(tarball_cache, expected_cksum, src_dir,
                                                        runner);
    }

    const auto cfg = fetch_sparse_config(norm_sparse, cache_root, offline, runner);
    if (!cfg) {
        return std::unexpected(cfg.error());
    }
    if (cfg->dl.empty()) {
        return std::unexpected("sparse registry config.json does not specify a 'dl' download URL");
    }

    std::string dl_url = replace_all(cfg->dl, "{crate}", record.name);
    dl_url = replace_all(dl_url, "{version}", record.vers);

    if (auto mk = argo::fs::create_directories(tarball_cache.parent_path()); !mk) {
        return std::unexpected(mk.error());
    }
    const auto tmp_dl = unique_sibling_tmp(tarball_cache, "dl-tmp");
    TempFileGuard dl_guard(tmp_dl);

    if (dl_url.starts_with("http://") || dl_url.starts_with("https://")) {
        if (offline) {
            return std::unexpected(std::format("cannot download '{}' in offline mode", dl_url));
        }
        argo::process::CommandSpec dl_cmd;
        dl_cmd.args = {"curl", "-fsSL", "--output", tmp_dl.string(), "--", dl_url};
        dl_cmd.capture_output = true;
        dl_cmd.capture_stderr_separately = true;
        const auto res = runner.run(dl_cmd);
        if (!res) {
            return std::unexpected(
                std::format("failed to launch curl for '{}': {}", dl_url, res.error()));
        }
        if (res->exit_code != 0) {
            const std::string_view detail =
                trim_ows(res->stderr_output.empty() ? res->output : res->stderr_output);
            return std::unexpected(std::format("failed to download '{}': curl exited {} ({})",
                                               dl_url, res->exit_code, detail));
        }
    } else {
        const std::filesystem::path local_src = argo::registry::file_url_to_path(dl_url);
        std::error_code cp_ec;
        std::filesystem::copy_file(local_src, tmp_dl,
                                   std::filesystem::copy_options::overwrite_existing, cp_ec);
        if (cp_ec) {
            return std::unexpected(std::format("failed to copy package tarball '{}': {}",
                                               local_src.string(), cp_ec.message()));
        }
    }

    const auto actual = argo::sha256::sha256_file(tmp_dl);
    if (!actual) {
        return std::unexpected(actual.error());
    }
    if (*actual != to_lower_ascii(expected_cksum)) {
        return std::unexpected(
            std::format("downloaded tarball '{}' failed SHA-256 check: expected '{}', got '{}'",
                        dl_url, expected_cksum, *actual));
    }

    std::error_code ren_ec;
    rename_with_retry(tmp_dl, tarball_cache, ren_ec);
    if (ren_ec) {
        return std::unexpected(std::format("failed to commit tarball '{}': {}",
                                           tarball_cache.string(), ren_ec.message()));
    }
    dl_guard.release();

    return argo::registry::extract_verified_tarball(tarball_cache, expected_cksum, src_dir, runner);
}

// ---------------------------------------------------------------------------
// SparseRegistryDependencyProvider
// ---------------------------------------------------------------------------

SparseRegistryDependencyProvider::SparseRegistryDependencyProvider(
    std::string sparse_url, std::filesystem::path cache_root, bool offline,
    argo::process::ProcessRunner& runner)
    : sparse_url_(std::move(sparse_url)), cache_root_(std::move(cache_root)), offline_(offline),
      runner_(&runner) {}

void SparseRegistryDependencyProvider::set_local_dependencies(
    std::string package, argo::semver::Version version,
    std::vector<argo::pubgrub::Dependency> deps) {
    local_deps_.insert_or_assign(std::make_pair(std::move(package), std::move(version)),
                                 std::move(deps));
}

std::expected<const std::vector<argo::registry::RegistryVersionRecord>*, std::string>
SparseRegistryDependencyProvider::load_records(std::string_view package) {
    if (const auto it = cache_.find(package); it != cache_.end()) {
        return &it->second;
    }
    auto loaded =
        fetch_sparse_package_records(sparse_url_, package, cache_root_, offline_, *runner_);
    if (!loaded) {
        return std::unexpected(loaded.error());
    }
    auto [it, _] = cache_.emplace(std::string(package), std::move(*loaded));
    return &it->second;
}

argo::semver::VersionSet
SparseRegistryDependencyProvider::requirement_to_version_set(std::string_view package,
                                                             const argo::semver::VersionReq& req) {
    auto recs = load_records(package);
    if (!recs) {
        return req.to_version_set();
    }
    std::vector<argo::semver::Version> candidates;
    candidates.reserve((*recs)->size());
    for (const auto& rec : **recs) {
        if (auto parsed_v = argo::semver::parse_version(rec.vers); parsed_v.has_value()) {
            candidates.push_back(std::move(*parsed_v));
        }
    }
    return req.to_version_set_for_candidates(candidates);
}

std::expected<std::vector<argo::pubgrub::PackageSummary>, std::string>
SparseRegistryDependencyProvider::list_versions(std::string_view package) {
    auto recs = load_records(package);
    if (!recs) {
        return std::unexpected(recs.error());
    }
    std::vector<argo::pubgrub::PackageSummary> summaries;
    summaries.reserve((*recs)->size());
    for (const auto& rec : **recs) {
        auto parsed_v = argo::semver::parse_version(rec.vers);
        if (!parsed_v) {
            return std::unexpected(std::format("invalid version '{}' in sparse index for '{}': {}",
                                               rec.vers, package, parsed_v.error()));
        }
        summaries.push_back(argo::pubgrub::PackageSummary{std::move(*parsed_v), rec.yanked});
    }
    return summaries;
}

std::expected<std::vector<argo::pubgrub::Dependency>, std::string>
SparseRegistryDependencyProvider::dependencies(std::string_view package,
                                               const argo::semver::Version& version) {
    const auto local_key = std::make_pair(std::string(package), version);
    if (const auto lit = local_deps_.find(local_key); lit != local_deps_.end()) {
        return lit->second;
    }

    auto recs = load_records(package);
    if (!recs) {
        return std::unexpected(recs.error());
    }
    for (const auto& rec : **recs) {
        auto parsed_v = argo::semver::parse_version(rec.vers);
        if (!parsed_v || *parsed_v != version) {
            continue;
        }
        std::vector<argo::pubgrub::Dependency> deps;
        for (const auto& d : rec.deps) {
            if (!d.kind.empty() && d.kind != "normal") {
                continue;
            }
            auto parsed_req = argo::semver::parse_version_req(d.req);
            if (!parsed_req) {
                return std::unexpected(
                    std::format("invalid version requirement '{}' for dependency '{}' of {} {}: {}",
                                d.req, d.name, package, version.to_string(), parsed_req.error()));
            }
            const std::string& target = d.package.empty() ? d.name : d.package;
            deps.push_back(
                argo::pubgrub::Dependency{target, requirement_to_version_set(target, *parsed_req)});
        }
        return deps;
    }
    return std::unexpected(std::format("version '{}' of '{}' not found in sparse registry",
                                       version.to_string(), package));
}

std::expected<argo::registry::RegistryVersionRecord, std::string>
SparseRegistryDependencyProvider::get_record(std::string_view package,
                                             const argo::semver::Version& version) {
    auto recs = load_records(package);
    if (!recs) {
        return std::unexpected(recs.error());
    }
    for (const auto& rec : **recs) {
        auto parsed_v = argo::semver::parse_version(rec.vers);
        if (parsed_v && *parsed_v == version) {
            return rec;
        }
    }
    return std::unexpected(std::format("version '{}' of '{}' not found in sparse registry",
                                       version.to_string(), package));
}

} // namespace argo::sparse_registry
