export module argo.cas;

import std;
import argo.fs;
import argo.json;
import argo.sha256;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.cas`)
// Native Module-Aware Content-Addressable Storage (CAS) cache:
// - Deterministic length-prefixed SHA-256 action keys over compiler
//   fingerprint, action kind, target triple, source content, sorted imported
//   BMI contents, and sorted header dependency contents.
// - Clang/GCC `-MMD -MF` Makefile depfile parser supporting line continuations
//   and escaped whitespace/special characters.
// - Crash-safe blob-first atomic commit (`blobs/<ab>/<sha>` then
//   `meta/<ab>/<key>.json`), integrity-verified restore (with Early-Cutoff
//   `commit_file_if_changed` for BMIs), corruption-resilient misses, and
//   80%-watermark LRU eviction.
// ---------------------------------------------------------------------------

export namespace argo::cas {

struct CasConfig {
    std::filesystem::path cache_dir = {};
    std::size_t max_bytes = 2048ULL * 1024ULL * 1024ULL;
    bool enabled = false;
};

struct CasDepInput {
    std::string logical_name = {};
    std::filesystem::path path = {};

    [[nodiscard]] bool operator==(const CasDepInput& other) const noexcept = default;
};

struct CasActionInputs {
    std::string compiler_fp = {};
    std::string action_kind = {};
    std::string target_triple = {};
    std::filesystem::path source_file = {};
    std::vector<CasDepInput> dep_bmis = {};
    std::vector<std::filesystem::path> header_deps = {};
};

struct CasArtifact {
    std::string role = {}; // e.g. "bmi", "obj"
    std::filesystem::path path = {};

    [[nodiscard]] bool operator==(const CasArtifact& other) const noexcept = default;
};

struct CasStats {
    std::size_t entries = 0;
    std::size_t blobs = 0;
    std::size_t total_bytes = 0;

    [[nodiscard]] bool operator==(const CasStats& other) const noexcept = default;
};

// Parses a Clang/GCC `-MMD -MF` Makefile depfile into unique dependency paths,
// handling `\\\n` / `\\\r\n` line continuations, escaped spaces (`\ `), and
// Windows drive-letter prefixes (`C:\...`, `C:/...`).
[[nodiscard]] std::vector<std::filesystem::path>
parse_makefile_depfile(std::string_view depfile_text);

// Parses an MSVC `/sourceDependencies` JSON depfile (`{"Data":{"Includes":[...]}}`)
// into unique dependency paths. Returns an error on malformed JSON or invalid schema.
[[nodiscard]] std::expected<std::vector<std::filesystem::path>, std::string>
parse_msvc_depfile_json(std::string_view json_text);

// Thread-safe per-build SHA-256 memo keyed by (path, mtime_ns, size) so
// immutable inputs (`std.pcm`, shared BMIs, system headers) are hashed at most
// once per build across all parallel worker threads.
class FileHashMemo {
  public:
    [[nodiscard]] std::expected<std::string, std::string>
    hash_file(const std::filesystem::path& path);

  private:
    struct Entry {
        std::int64_t mtime_ns = 0;
        std::uintmax_t size = 0;
        std::string sha256 = {};
    };

    std::mutex mtx_;
    std::map<std::filesystem::path, Entry> cache_;
};

// Computes a deterministic 64-char hex SHA-256 action key from canonical action
// metadata, source file SHA-256, sorted dep BMI SHA-256s, and sorted header
// dependency SHA-256s. When `memo` is non-null, reuses per-build file hashes.
[[nodiscard]] std::expected<std::string, std::string> compute_cas_key(const CasActionInputs& inputs,
                                                                      FileHashMemo* memo = nullptr);

class CasStore {
  public:
    explicit CasStore(CasConfig config);

    [[nodiscard]] const CasConfig& config() const noexcept;
    [[nodiscard]] bool enabled() const noexcept;

    // Attempts to restore every artifact in `expected_outputs` for `key`.
    // Verifies every referenced blob's SHA-256 BEFORE modifying any output path,
    // commits BMIs via `commit_file_if_changed`, and touches metadata mtime for LRU.
    // Returns `false` on cache miss or corrupted/missing blob (never fails builds
    // due to cache corruption).
    [[nodiscard]] std::expected<bool, std::string>
    try_restore(std::string_view key, std::span<const CasArtifact> expected_outputs);

    // Stores `produced_outputs` under `key` using blob-first atomic commit
    // (`blobs/<ab>/<blob_sha>` then `meta/<ab>/<key>.json`), then enforces
    // 80%-watermark LRU eviction when total blob bytes exceed `config.max_bytes`.
    [[nodiscard]] std::expected<void, std::string>
    store(std::string_view key, std::span<const CasArtifact> produced_outputs);

    // Enforces the 80%-watermark LRU size cap if total blob bytes exceed `max_bytes`.
    [[nodiscard]] std::expected<void, std::string> evict_if_needed();

    // Inspects on-disk CAS entry count, blob count, and total blob bytes.
    [[nodiscard]] std::expected<CasStats, std::string> stats() const;

  private:
    void touch_meta_mtime(const std::filesystem::path& meta_path);
    [[nodiscard]] std::expected<void, std::string> evict_if_needed_locked();

    CasConfig config_;
    std::unique_ptr<std::shared_mutex> mutex_;
    std::unique_ptr<std::mutex> touch_mutex_;
    std::filesystem::file_time_type last_touch_ = std::filesystem::file_time_type::min();
};

} // namespace argo::cas

// ---------------------------------------------------------------------------
// Implementation
// ---------------------------------------------------------------------------

namespace argo::cas {

namespace {

using argo::json::JsonValue;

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

    TempFileGuard(TempFileGuard&& other) noexcept
        : path(std::move(other.path)), active(std::exchange(other.active, false)) {}

    TempFileGuard& operator=(TempFileGuard&& other) noexcept {
        if (this != &other) {
            if (active && !path.empty()) {
                std::error_code ec;
                std::filesystem::remove(path, ec);
            }
            path = std::move(other.path);
            active = std::exchange(other.active, false);
        }
        return *this;
    }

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

[[nodiscard]] bool is_safe_cas_key(std::string_view key) noexcept {
    if (key.size() < 2) {
        return false;
    }
    for (const char ch : key) {
        const bool ok = (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'z') ||
                        (ch >= 'A' && ch <= 'Z') || ch == '-' || ch == '_';
        if (!ok) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool is_bmi_role(std::string_view role) noexcept {
    return role == "bmi" || role == "pcm" || role == "gcm" || role == "ifc";
}

[[nodiscard]] bool is_temp_filename(std::string_view name) noexcept {
    return name.find(".argo-tmp-") != std::string_view::npos ||
           name.find(".cas-blob-") != std::string_view::npos ||
           name.find(".cas-restore-") != std::string_view::npos;
}

void feed_field(argo::sha256::Sha256Hasher& hasher, std::string_view tag, std::string_view value) {
    hasher.update(tag);
    hasher.update(":");
    hasher.update(std::to_string(value.size()));
    hasher.update(":");
    hasher.update(value);
    hasher.update("\n");
}

struct StoredArtifactMeta {
    std::string role;
    std::string sha256;
    std::size_t size = 0;
};

[[nodiscard]] std::optional<std::vector<StoredArtifactMeta>>
parse_meta_artifacts(std::string_view json_text) {
    auto parsed = argo::json::parse_json(json_text);
    if (!parsed || !parsed->is_object()) {
        return std::nullopt;
    }
    const auto* ver_v = parsed->find("version");
    if (ver_v == nullptr || !ver_v->is_int() || *ver_v->as_int() != 1) {
        return std::nullopt;
    }
    const auto* arts_v = parsed->find("artifacts");
    if (arts_v == nullptr || !arts_v->is_array()) {
        return std::nullopt;
    }

    std::vector<StoredArtifactMeta> out;
    out.reserve(arts_v->as_array()->size());
    for (const auto& elem : *arts_v->as_array()) {
        if (!elem.is_object()) {
            return std::nullopt;
        }
        const auto* role_v = elem.find("role");
        const auto* sha_v = elem.find("sha256");
        const auto* size_v = elem.find("size");
        if (role_v == nullptr || !role_v->is_string() || role_v->as_string()->empty()) {
            return std::nullopt;
        }
        if (sha_v == nullptr || !sha_v->is_string() || !is_safe_cas_key(*sha_v->as_string())) {
            return std::nullopt;
        }
        if (size_v == nullptr || !size_v->is_int() || *size_v->as_int() < 0) {
            return std::nullopt;
        }
        out.push_back(StoredArtifactMeta{
            *role_v->as_string(),
            *sha_v->as_string(),
            static_cast<std::size_t>(*size_v->as_int()),
        });
    }
    return out;
}

[[nodiscard]] std::filesystem::path meta_path_for(const std::filesystem::path& cache_dir,
                                                  std::string_view key) {
    const std::string shard(key.substr(0, 2));
    return cache_dir / "meta" / shard / (std::string(key) + ".json");
}

[[nodiscard]] std::filesystem::path blob_path_for(const std::filesystem::path& cache_dir,
                                                  std::string_view blob_sha) {
    const std::string shard(blob_sha.substr(0, 2));
    return cache_dir / "blobs" / shard / std::string(blob_sha);
}

// Collapses Makefile `\\\r?\n` line continuations into spaces while preserving
// all other escape sequences intact for per-line tokenization.
[[nodiscard]] std::string collapse_makefile_continuations(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    std::size_t i = 0;
    while (i < text.size()) {
        if (text[i] == '\\') {
            std::size_t bs_count = 0;
            while (i + bs_count < text.size() && text[i + bs_count] == '\\') {
                ++bs_count;
            }
            const std::size_t after = i + bs_count;
            const bool followed_by_lf = after < text.size() && text[after] == '\n';
            const bool followed_by_crlf =
                after + 1 < text.size() && text[after] == '\r' && text[after + 1] == '\n';
            if ((bs_count % 2 == 1) && (followed_by_lf || followed_by_crlf)) {
                // Keep any preceding paired backslashes, collapse `\\\r?\n` to space.
                out.append(bs_count - 1, '\\');
                out.push_back(' ');
                i = after + (followed_by_crlf ? 2 : 1);
                continue;
            }
            out.append(bs_count, '\\');
            i = after;
            continue;
        }
        out.push_back(text[i]);
        ++i;
    }
    return out;
}

[[nodiscard]] bool is_ascii_letter(char ch) noexcept {
    return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z');
}

// Finds the first unescaped `:` separating Make rule target(s) from prerequisites,
// ignoring Windows drive-letter colons (e.g. `C:\...` or `C:/...`).
[[nodiscard]] std::size_t find_unescaped_colon(std::string_view line) noexcept {
    std::size_t i = 0;
    while (i < line.size()) {
        if (line[i] == '\\' && i + 1 < line.size()) {
            i += 2;
            continue;
        }
        if (line[i] == ':') {
            const bool preceded_by_drive_letter =
                i >= 1 && is_ascii_letter(line[i - 1]) &&
                (i == 1 || line[i - 2] == ' ' || line[i - 2] == '\t');
            const bool followed_by_sep =
                (i + 1 < line.size()) && (line[i + 1] == '\\' || line[i + 1] == '/');
            if (preceded_by_drive_letter && followed_by_sep) {
                ++i;
                continue;
            }
            return i;
        }
        ++i;
    }
    return std::string_view::npos;
}

} // namespace

std::vector<std::filesystem::path> parse_makefile_depfile(std::string_view depfile_text) {
    const std::string joined = collapse_makefile_continuations(depfile_text);
    std::vector<std::filesystem::path> deps;
    std::set<std::string> seen;

    std::size_t pos = 0;
    while (pos <= joined.size()) {
        const auto nl = joined.find('\n', pos);
        std::string_view line = (nl == std::string_view::npos)
                                    ? std::string_view(joined).substr(pos)
                                    : std::string_view(joined).substr(pos, nl - pos);
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }

        // Skip leading whitespace and comment/empty lines.
        std::size_t start = 0;
        while (start < line.size() && (line[start] == ' ' || line[start] == '\t')) {
            ++start;
        }
        if (start < line.size() && line[start] != '#') {
            const auto colon = find_unescaped_colon(line.substr(start));
            if (colon != std::string_view::npos) {
                const std::string_view rhs = line.substr(start + colon + 1);
                std::string token;
                std::size_t i = 0;

                auto flush_token = [&deps, &seen, &token]() {
                    if (!token.empty()) {
                        if (seen.insert(token).second) {
                            deps.emplace_back(token);
                        }
                        token.clear();
                    }
                };

                while (i < rhs.size()) {
                    const char ch = rhs[i];
                    if (ch == ' ' || ch == '\t' || ch == '\r') {
                        flush_token();
                        ++i;
                        continue;
                    }
                    if (ch == '\\' && i + 1 < rhs.size()) {
                        // Count contiguous backslashes before a special char or whitespace.
                        std::size_t bs = 0;
                        while (i + bs < rhs.size() && rhs[i + bs] == '\\') {
                            ++bs;
                        }
                        if (i + bs < rhs.size()) {
                            const char next = rhs[i + bs];
                            if (next == ' ' || next == '\t' || next == '#' || next == ':') {
                                token.append(bs / 2, '\\');
                                if (bs % 2 == 1) {
                                    token.push_back(next);
                                    i += bs + 1;
                                } else {
                                    // Even backslashes before delimiter: delimiter ends token.
                                    i += bs;
                                }
                                continue;
                            }
                        }
                        token.append(bs, '\\');
                        i += bs;
                        continue;
                    }
                    if (ch == '$' && i + 1 < rhs.size() && rhs[i + 1] == '$') {
                        token.push_back('$');
                        i += 2;
                        continue;
                    }
                    token.push_back(ch);
                    ++i;
                }
                flush_token();
            }
        }

        if (nl == std::string_view::npos) {
            break;
        }
        pos = nl + 1;
    }

    return deps;
}

std::expected<std::vector<std::filesystem::path>, std::string>
parse_msvc_depfile_json(std::string_view json_text) {
    // Strip optional UTF-8 BOM if emitted by MSVC tooling.
    if (json_text.size() >= 3 && static_cast<unsigned char>(json_text[0]) == 0xEF &&
        static_cast<unsigned char>(json_text[1]) == 0xBB &&
        static_cast<unsigned char>(json_text[2]) == 0xBF) {
        json_text.remove_prefix(3);
    }

    auto parsed = argo::json::parse_json(json_text);
    if (!parsed) {
        return std::unexpected(std::format("invalid MSVC depfile JSON: {}", parsed.error()));
    }
    if (!parsed->is_object()) {
        return std::unexpected("invalid MSVC depfile JSON: root must be an object");
    }

    const auto* data_v = parsed->find("Data");
    if (data_v == nullptr || !data_v->is_object()) {
        return std::unexpected("invalid MSVC depfile JSON: missing 'Data' object");
    }

    const auto* includes_v = data_v->find("Includes");
    if (includes_v == nullptr || includes_v->is_null()) {
        return std::vector<std::filesystem::path>{};
    }
    if (!includes_v->is_array()) {
        return std::unexpected("invalid MSVC depfile JSON: 'Data.Includes' must be an array");
    }

    std::vector<std::filesystem::path> deps;
    std::set<std::string> seen;
    deps.reserve(includes_v->as_array()->size());
    for (const auto& elem : *includes_v->as_array()) {
        const auto* str = elem.as_string();
        if (str == nullptr) {
            return std::unexpected(
                "invalid MSVC depfile JSON: 'Data.Includes' elements must be strings");
        }
        if (!str->empty() && seen.insert(*str).second) {
            deps.emplace_back(*str);
        }
    }
    return deps;
}

std::expected<std::string, std::string> FileHashMemo::hash_file(const std::filesystem::path& path) {
    const auto meta = argo::fs::file_meta(path);
    if (meta) {
        std::scoped_lock lock(mtx_);
        if (const auto it = cache_.find(path); it != cache_.end() &&
                                               it->second.mtime_ns == meta->mtime_ns &&
                                               it->second.size == meta->size) {
            return it->second.sha256;
        }
    }

    auto computed = argo::sha256::sha256_file(path);
    if (!computed) {
        return std::unexpected(computed.error());
    }

    if (meta) {
        std::scoped_lock lock(mtx_);
        cache_.insert_or_assign(path, Entry{meta->mtime_ns, meta->size, *computed});
    }
    return computed;
}

std::expected<std::string, std::string> compute_cas_key(const CasActionInputs& inputs,
                                                        FileHashMemo* memo) {
    if (inputs.source_file.empty()) {
        return std::unexpected("CAS action key requires a non-empty source_file");
    }

    const auto hash_one = [memo](const std::filesystem::path& p) {
        return memo != nullptr ? memo->hash_file(p) : argo::sha256::sha256_file(p);
    };

    const auto src_sha = hash_one(inputs.source_file);
    if (!src_sha) {
        return std::unexpected(std::format("failed to hash source file '{}': {}",
                                           inputs.source_file.string(), src_sha.error()));
    }

    std::vector<std::pair<std::string, std::string>> sorted_bmis;
    sorted_bmis.reserve(inputs.dep_bmis.size());
    for (const auto& dep : inputs.dep_bmis) {
        const auto bmi_sha = hash_one(dep.path);
        if (!bmi_sha) {
            return std::unexpected(std::format("failed to hash dependency BMI '{}' ({}): {}",
                                               dep.path.string(), dep.logical_name,
                                               bmi_sha.error()));
        }
        sorted_bmis.emplace_back(dep.logical_name, *bmi_sha);
    }
    std::ranges::sort(sorted_bmis);
    sorted_bmis.erase(std::ranges::unique(sorted_bmis).begin(), sorted_bmis.end());

    std::vector<std::pair<std::string, std::string>> sorted_headers;
    sorted_headers.reserve(inputs.header_deps.size());
    for (const auto& hdr : inputs.header_deps) {
        const auto hdr_sha = hash_one(hdr);
        if (!hdr_sha) {
            return std::unexpected(
                std::format("failed to hash header '{}': {}", hdr.string(), hdr_sha.error()));
        }
        sorted_headers.emplace_back(hdr.filename().generic_string(), *hdr_sha);
    }
    std::ranges::sort(sorted_headers);
    sorted_headers.erase(std::ranges::unique(sorted_headers).begin(), sorted_headers.end());

    argo::sha256::Sha256Hasher hasher;
    feed_field(hasher, "domain", "argo-cas-v1");
    feed_field(hasher, "compiler_fp", inputs.compiler_fp);
    feed_field(hasher, "action_kind", inputs.action_kind);
    feed_field(hasher, "target_triple", inputs.target_triple);
    feed_field(hasher, "source_sha256", *src_sha);

    feed_field(hasher, "dep_bmi_count", std::to_string(sorted_bmis.size()));
    for (const auto& [name, sha] : sorted_bmis) {
        feed_field(hasher, "dep_bmi_name", name);
        feed_field(hasher, "dep_bmi_sha256", sha);
    }

    feed_field(hasher, "header_count", std::to_string(sorted_headers.size()));
    for (const auto& [fname, sha] : sorted_headers) {
        feed_field(hasher, "header_name", fname);
        feed_field(hasher, "header_sha256", sha);
    }

    return hasher.finalize_hex();
}

// ---------------------------------------------------------------------------
// CasStore
// ---------------------------------------------------------------------------

CasStore::CasStore(CasConfig config)
    : config_(std::move(config)), mutex_(std::make_unique<std::shared_mutex>()),
      touch_mutex_(std::make_unique<std::mutex>()) {}

const CasConfig& CasStore::config() const noexcept {
    return config_;
}

bool CasStore::enabled() const noexcept {
    return config_.enabled;
}

void CasStore::touch_meta_mtime(const std::filesystem::path& meta_path) {
    std::scoped_lock touch_lock(*touch_mutex_);
    auto now = std::filesystem::file_time_type::clock::now();
    if (last_touch_ != std::filesystem::file_time_type::min() && now <= last_touch_) {
        now = last_touch_ + std::chrono::milliseconds(1);
    }
    last_touch_ = now;
    std::error_code ec;
    std::filesystem::last_write_time(meta_path, now, ec);
}

std::expected<bool, std::string>
CasStore::try_restore(std::string_view key, std::span<const CasArtifact> expected_outputs) {
    if (!config_.enabled || config_.cache_dir.empty()) {
        return false;
    }
    if (!is_safe_cas_key(key) || expected_outputs.empty()) {
        return false;
    }

    // Shared lock allows all parallel build workers to restore and SHA-256 verify
    // blobs concurrently while preventing `store()`/`evict_if_needed()` from
    // sweeping referenced blobs mid-restore.
    std::shared_lock lock(*mutex_);

    const auto meta_path = meta_path_for(config_.cache_dir, key);
    const auto meta_exists = argo::fs::exists(meta_path);
    if (!meta_exists || !*meta_exists) {
        return false;
    }

    const auto meta_raw = argo::fs::read_text_file(meta_path);
    if (!meta_raw) {
        return false;
    }

    const auto parsed_arts = parse_meta_artifacts(*meta_raw);
    if (!parsed_arts) {
        return false;
    }

    std::map<std::string, std::string, std::less<>> role_to_sha;
    for (const auto& art : *parsed_arts) {
        role_to_sha.insert_or_assign(art.role, art.sha256);
    }

    struct StagedRestore {
        std::string role;
        std::filesystem::path dst_path;
        TempFileGuard tmp_guard;
    };

    std::vector<StagedRestore> staged;
    staged.reserve(expected_outputs.size());

    // Stage and SHA-256 verify EVERY blob BEFORE touching any destination file.
    for (const auto& req : expected_outputs) {
        const auto it = role_to_sha.find(req.role);
        if (it == role_to_sha.end()) {
            return false;
        }
        const std::string& expected_sha = it->second;
        const auto b_path = blob_path_for(config_.cache_dir, expected_sha);

        std::error_code ec;
        if (!std::filesystem::is_regular_file(b_path, ec) || ec) {
            return false;
        }

        if (const auto parent = req.path.parent_path(); !parent.empty()) {
            if (auto mk = argo::fs::create_directories(parent); !mk) {
                return std::unexpected(mk.error());
            }
        }

        auto tmp_path = unique_sibling_tmp(req.path, "cas-restore");
        TempFileGuard guard(tmp_path);

        std::filesystem::copy_file(b_path, tmp_path,
                                   std::filesystem::copy_options::overwrite_existing, ec);
        if (ec) {
            // Treat unreadable/corrupt blob copy as a graceful cache miss.
            return false;
        }

        const auto actual_sha = argo::sha256::sha256_file(tmp_path);
        if (!actual_sha || *actual_sha != expected_sha) {
            // Corrupted blob detected: temp files auto-clean via RAII, graceful miss!
            return false;
        }

        staged.push_back(StagedRestore{req.role, req.path, std::move(guard)});
    }

    // All blobs passed SHA-256 verification; commit them atomically.
    for (auto& item : staged) {
        if (is_bmi_role(item.role)) {
            auto committed = argo::fs::commit_file_if_changed(item.tmp_guard.path, item.dst_path);
            if (!committed) {
                return std::unexpected(committed.error());
            }
            item.tmp_guard.release();
        } else {
            std::error_code ec;
            std::filesystem::rename(item.tmp_guard.path, item.dst_path, ec);
            if (ec) {
                return std::unexpected(std::format("failed to restore CAS artifact '{}': {}",
                                                   item.dst_path.string(), ec.message()));
            }
            item.tmp_guard.release();
        }
    }

    touch_meta_mtime(meta_path);
    return true;
}

std::expected<void, std::string> CasStore::store(std::string_view key,
                                                 std::span<const CasArtifact> produced_outputs) {
    if (!config_.enabled) {
        return {};
    }
    if (config_.cache_dir.empty()) {
        return std::unexpected("CAS cache_dir cannot be empty when CAS is enabled");
    }
    if (!is_safe_cas_key(key)) {
        return std::unexpected(std::format("invalid CAS key '{}'", key));
    }
    if (produced_outputs.empty()) {
        return std::unexpected("CAS store requires at least one output artifact");
    }

    // Pre-validate and SHA-256 hash produced outputs before acquiring `*mutex_`
    // so expensive file hashing scales across parallel compiler workers.
    struct HashedOutput {
        std::string role;
        std::filesystem::path src_path;
        std::string sha256;
        std::size_t size = 0;
    };

    std::vector<HashedOutput> hashed;
    hashed.reserve(produced_outputs.size());
    std::set<std::string> seen_roles;

    for (const auto& art : produced_outputs) {
        if (art.role.empty()) {
            return std::unexpected("CAS artifact role cannot be empty");
        }
        if (!seen_roles.insert(art.role).second) {
            return std::unexpected(std::format("duplicate CAS artifact role '{}'", art.role));
        }

        const auto blob_sha = argo::sha256::sha256_file(art.path);
        if (!blob_sha) {
            return std::unexpected(std::format("failed to hash artifact '{}' for CAS store: {}",
                                               art.path.string(), blob_sha.error()));
        }

        std::error_code sz_ec;
        const auto raw_size = std::filesystem::file_size(art.path, sz_ec);
        if (sz_ec) {
            return std::unexpected(std::format("failed to inspect artifact size '{}': {}",
                                               art.path.string(), sz_ec.message()));
        }

        hashed.push_back(
            HashedOutput{art.role, art.path, *blob_sha, static_cast<std::size_t>(raw_size)});
    }

    // Serialize blob-first commit + metadata commit + LRU eviction under an
    // exclusive write lock so parallel worker threads can never sweep a newly
    // written blob before its metadata file is committed.
    std::unique_lock lock(*mutex_);

    // Step 1: Blob-first atomic commit.
    for (const auto& item : hashed) {
        const auto b_path = blob_path_for(config_.cache_dir, item.sha256);
        if (auto mk = argo::fs::create_directories(b_path.parent_path()); !mk) {
            return std::unexpected(mk.error());
        }

        // Only write blob if absent or existing blob fails integrity check.
        bool need_write = true;
        std::error_code ex_ec;
        if (std::filesystem::is_regular_file(b_path, ex_ec) && !ex_ec) {
            const auto existing_sha = argo::sha256::sha256_file(b_path);
            if (existing_sha && *existing_sha == item.sha256) {
                need_write = false;
            }
        }

        if (need_write) {
            const auto tmp_blob = unique_sibling_tmp(b_path, "cas-blob");
            TempFileGuard guard(tmp_blob);
            std::error_code cp_ec;
            std::filesystem::copy_file(item.src_path, tmp_blob,
                                       std::filesystem::copy_options::overwrite_existing, cp_ec);
            if (cp_ec) {
                return std::unexpected(std::format("failed to stage CAS blob '{}': {}",
                                                   b_path.string(), cp_ec.message()));
            }
            std::error_code ren_ec;
            std::filesystem::rename(tmp_blob, b_path, ren_ec);
            if (ren_ec) {
                return std::unexpected(std::format("failed to commit CAS blob '{}': {}",
                                                   b_path.string(), ren_ec.message()));
            }
            guard.release();
        }
    }

    // Step 2: Atomic metadata commit (`meta/<ab>/<key>.json`).
    JsonValue::Array arts_arr;
    arts_arr.reserve(hashed.size());
    for (const auto& item : hashed) {
        JsonValue::Object art_obj;
        art_obj.emplace("role", JsonValue{item.role});
        art_obj.emplace("sha256", JsonValue{item.sha256});
        art_obj.emplace("size", JsonValue{static_cast<std::int64_t>(item.size)});
        arts_arr.emplace_back(std::move(art_obj));
    }

    JsonValue::Object root_obj;
    root_obj.emplace("version", JsonValue{std::int64_t{1}});
    root_obj.emplace("key", JsonValue{std::string(key)});
    root_obj.emplace("artifacts", JsonValue{std::move(arts_arr)});

    const auto meta_path = meta_path_for(config_.cache_dir, key);
    if (auto mk = argo::fs::create_directories(meta_path.parent_path()); !mk) {
        return std::unexpected(mk.error());
    }
    if (auto w = argo::fs::write_text_file_atomic(
            meta_path, argo::json::serialize_json(JsonValue{std::move(root_obj)}, false));
        !w) {
        return std::unexpected(w.error());
    }
    touch_meta_mtime(meta_path);

    // Step 3: Enforce 80%-watermark LRU eviction when cache exceeds `max_bytes`.
    return evict_if_needed_locked();
}

std::expected<void, std::string> CasStore::evict_if_needed() {
    if (!config_.enabled || config_.cache_dir.empty() || config_.max_bytes == 0) {
        return {};
    }
    std::unique_lock lock(*mutex_);
    return evict_if_needed_locked();
}

std::expected<void, std::string> CasStore::evict_if_needed_locked() {
    if (!config_.enabled || config_.cache_dir.empty() || config_.max_bytes == 0) {
        return {};
    }

    const auto blobs_dir = config_.cache_dir / "blobs";
    const auto meta_dir = config_.cache_dir / "meta";

    std::map<std::string, std::pair<std::filesystem::path, std::size_t>> live_blobs;
    std::size_t total_bytes = 0;

    std::error_code ec;
    if (std::filesystem::is_directory(blobs_dir, ec) && !ec) {
        for (std::filesystem::recursive_directory_iterator it(blobs_dir, ec), end; it != end && !ec;
             it.increment(ec)) {
            std::error_code entry_ec;
            if (!it->is_regular_file(entry_ec) || entry_ec) {
                continue;
            }
            const std::string fname = it->path().filename().string();
            if (is_temp_filename(fname)) {
                continue;
            }
            const auto sz = static_cast<std::size_t>(it->file_size(entry_ec));
            if (entry_ec) {
                continue;
            }
            live_blobs.emplace(fname, std::make_pair(it->path(), sz));
            total_bytes += sz;
        }
    }

    if (total_bytes <= config_.max_bytes) {
        return {};
    }

    struct MetaEntry {
        std::filesystem::path path;
        std::filesystem::file_time_type mtime;
        std::vector<std::string> unique_blobs;
    };

    std::vector<MetaEntry> entries;
    std::map<std::string, std::size_t> refcounts;

    ec.clear();
    if (std::filesystem::is_directory(meta_dir, ec) && !ec) {
        for (std::filesystem::recursive_directory_iterator it(meta_dir, ec), end; it != end && !ec;
             it.increment(ec)) {
            std::error_code entry_ec;
            if (!it->is_regular_file(entry_ec) || entry_ec) {
                continue;
            }
            const std::string fname = it->path().filename().string();
            if (is_temp_filename(fname) || it->path().extension() != ".json") {
                continue;
            }
            const auto mtime = std::filesystem::last_write_time(it->path(), entry_ec);
            if (entry_ec) {
                continue;
            }
            const auto raw = argo::fs::read_text_file(it->path());
            if (!raw) {
                continue;
            }
            const auto parsed = parse_meta_artifacts(*raw);
            if (!parsed) {
                // Corrupt metadata file: discard safely during eviction.
                std::error_code rm_ec;
                std::filesystem::remove(it->path(), rm_ec);
                continue;
            }

            std::set<std::string> uniq;
            for (const auto& art : *parsed) {
                uniq.insert(art.sha256);
            }
            std::vector<std::string> blob_list(uniq.begin(), uniq.end());
            for (const auto& sha : blob_list) {
                ++refcounts[sha];
            }
            entries.push_back(MetaEntry{it->path(), mtime, std::move(blob_list)});
        }
    }

    // First sweep any orphaned blobs with refcount == 0.
    for (auto it = live_blobs.begin(); it != live_blobs.end();) {
        if (!refcounts.contains(it->first)) {
            std::error_code rm_ec;
            std::filesystem::remove(it->second.first, rm_ec);
            total_bytes -= std::min(total_bytes, it->second.second);
            it = live_blobs.erase(it);
        } else {
            ++it;
        }
    }

    const std::size_t target_bytes = (config_.max_bytes * 80ULL) / 100ULL;
    if (total_bytes <= target_bytes) {
        return {};
    }

    // Sort least-recently-used entries first (oldest mtime first, path tie-breaker).
    std::ranges::sort(entries, [](const MetaEntry& a, const MetaEntry& b) {
        if (a.mtime != b.mtime) {
            return a.mtime < b.mtime;
        }
        return a.path < b.path;
    });

    for (const auto& entry : entries) {
        if (total_bytes <= target_bytes) {
            break;
        }
        std::error_code rm_ec;
        std::filesystem::remove(entry.path, rm_ec);
        for (const auto& sha : entry.unique_blobs) {
            auto rc_it = refcounts.find(sha);
            if (rc_it != refcounts.end() && rc_it->second > 0) {
                --rc_it->second;
                if (rc_it->second == 0) {
                    if (auto b_it = live_blobs.find(sha); b_it != live_blobs.end()) {
                        std::error_code b_rm_ec;
                        std::filesystem::remove(b_it->second.first, b_rm_ec);
                        total_bytes -= std::min(total_bytes, b_it->second.second);
                        live_blobs.erase(b_it);
                    }
                }
            }
        }
    }

    return {};
}

std::expected<CasStats, std::string> CasStore::stats() const {
    CasStats out;
    if (config_.cache_dir.empty()) {
        return out;
    }

    const auto meta_dir = config_.cache_dir / "meta";
    const auto blobs_dir = config_.cache_dir / "blobs";

    std::error_code ec;
    if (std::filesystem::is_directory(meta_dir, ec) && !ec) {
        for (std::filesystem::recursive_directory_iterator it(meta_dir, ec), end; it != end && !ec;
             it.increment(ec)) {
            std::error_code entry_ec;
            if (!it->is_regular_file(entry_ec) || entry_ec) {
                continue;
            }
            const std::string fname = it->path().filename().string();
            if (!is_temp_filename(fname) && it->path().extension() == ".json") {
                ++out.entries;
            }
        }
        if (ec) {
            return std::unexpected(std::format("failed to scan CAS meta directory '{}': {}",
                                               meta_dir.string(), ec.message()));
        }
    }

    ec.clear();
    if (std::filesystem::is_directory(blobs_dir, ec) && !ec) {
        for (std::filesystem::recursive_directory_iterator it(blobs_dir, ec), end; it != end && !ec;
             it.increment(ec)) {
            std::error_code entry_ec;
            if (!it->is_regular_file(entry_ec) || entry_ec) {
                continue;
            }
            const std::string fname = it->path().filename().string();
            if (is_temp_filename(fname)) {
                continue;
            }
            const auto sz = it->file_size(entry_ec);
            if (!entry_ec) {
                ++out.blobs;
                out.total_bytes += static_cast<std::size_t>(sz);
            }
        }
        if (ec) {
            return std::unexpected(std::format("failed to scan CAS blobs directory '{}': {}",
                                               blobs_dir.string(), ec.message()));
        }
    }

    return out;
}

} // namespace argo::cas
