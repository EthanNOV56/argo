export module argo.registry;

import std;
import argo.fs;
import argo.json;
import argo.process;
import argo.sha256;
import argo.semver;
import argo.pubgrub;
import argo.git_source;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.registry`)
// Cargo-style Git Index Registry protocol: sharded JSON Lines metadata,
// deterministic .tar.gz packaging, SHA-256 + path-traversal/symlink-escape
// guarded extraction, sync/search/fetch/publish/yank operations, and a
// PubGrub DependencyProvider backed directly by a synced registry index.
// ---------------------------------------------------------------------------

export namespace argo::registry {

struct RegistryDep {
    std::string name = {};
    std::string req = {};
    std::string kind = "normal"; // "normal" | "dev" | "build"
    std::string package = {};    // non-empty if renamed dependency

    [[nodiscard]] bool operator==(const RegistryDep& other) const noexcept = default;
};

enum class RegistrySourceKind : std::uint8_t {
    Tarball,
    Git,
};

struct RegistryVersionRecord {
    std::string name = {};
    std::string vers = {};
    std::string description = {};
    std::string license = {};
    std::string cksum = {};
    std::string git_url = {};
    std::string git_rev = {};
    RegistrySourceKind source_kind = RegistrySourceKind::Tarball;
    std::vector<RegistryDep> deps = {};
    bool yanked = false;

    [[nodiscard]] bool operator==(const RegistryVersionRecord& other) const noexcept = default;
};

struct RegistryConfig {
    std::string dl = {};
    std::string api = {};

    [[nodiscard]] bool operator==(const RegistryConfig& other) const noexcept = default;
};

struct PackedTarball {
    std::filesystem::path tarball_path;
    std::string sha256_hex;
};

struct SearchHit {
    std::string name;
    std::string latest_version;
    std::string description;

    [[nodiscard]] bool operator==(const SearchHit& other) const noexcept = default;
};

// Computes Cargo-compatible sharded relative path for a package name:
// len 1 -> `1/<n>`, len 2 -> `2/<n>`, len 3 -> `3/<n[0]>/<n>`, len >= 4 ->
// `<n[0..2]>/<n[2..4]>/<n>`.
[[nodiscard]] std::expected<std::filesystem::path, std::string>
index_relative_path(std::string_view pkg_name);

// Parses/serializes compact deterministic JSON Lines index records.
[[nodiscard]] std::expected<RegistryVersionRecord, std::string>
parse_index_record(std::string_view json_line);
[[nodiscard]] std::expected<std::vector<RegistryVersionRecord>, std::string>
parse_index_lines(std::string_view content);
[[nodiscard]] std::string serialize_index_record(const RegistryVersionRecord& record);
[[nodiscard]] std::string serialize_index_lines(std::span<const RegistryVersionRecord> records);

// Converts a `file://` URL (or local path) into a normalized filesystem path:
// - `file:///C:/foo` -> `C:/foo`
// - `file://C:/foo`  -> `C:/foo`
// - `file://localhost/C:/foo` -> `C:/foo`
// - `file:///tmp/foo` -> `/tmp/foo`
[[nodiscard]] std::filesystem::path file_url_to_path(std::string_view url_or_path);

// Creates a byte-deterministic `.tar.gz` archive of `pkg_dir` (excluding `.git/`, `target/`,
// `.argo/`, `.DS_Store`, `*.tmp.*`), atomically committing to `output_tar_gz`.
[[nodiscard]] std::expected<PackedTarball, std::string>
pack_deterministic_tarball(const std::filesystem::path& pkg_dir, std::string_view name,
                           std::string_view version, const std::filesystem::path& output_tar_gz,
                           argo::process::ProcessRunner& runner);

// Verifies SHA-256 checksum FIRST, validates all tar entry paths and symlink/hardlink targets
// against path traversal and escapes, and atomically extracts into `dest_dir`.
[[nodiscard]] std::expected<std::filesystem::path, std::string>
extract_verified_tarball(const std::filesystem::path& tarball_path, std::string_view expected_cksum,
                         const std::filesystem::path& dest_dir,
                         argo::process::ProcessRunner& runner);

// Clones or updates a Git Index registry into `<cache_root>/registry/index/<reg_hash16>`.
[[nodiscard]] std::expected<std::filesystem::path, std::string>
sync_registry_index(std::string_view index_url, const std::filesystem::path& cache_root,
                    bool offline, argo::process::ProcessRunner& runner);

// Reads `<index_dir>/config.json`.
[[nodiscard]] std::expected<RegistryConfig, std::string>
read_registry_config(const std::filesystem::path& index_dir);

// Looks up all published version records for `pkg_name` (returns empty vector if absent).
[[nodiscard]] std::expected<std::vector<RegistryVersionRecord>, std::string>
lookup_registry_package(const std::filesystem::path& index_dir, std::string_view pkg_name);

// Case-insensitive substring search over non-yanked packages in `index_dir`.
[[nodiscard]] std::expected<std::vector<SearchHit>, std::string>
search_registry(const std::filesystem::path& index_dir, std::string_view query,
                std::size_t limit = 10);

// Fetches (with SHA-256 enforcement) and extracts a registry package version, or checks out
// its Git source if `record.source_kind == RegistrySourceKind::Git`.
[[nodiscard]] std::expected<std::filesystem::path, std::string>
fetch_registry_package(const std::filesystem::path& index_dir, const RegistryVersionRecord& record,
                       const std::filesystem::path& cache_root, bool offline,
                       argo::process::ProcessRunner& runner);

// Packages `pkg_dir` into a deterministic tarball, copies it to the registry package store,
// appends its JSON Lines record to the sharded index, and commits the update (unless `dry_run`).
[[nodiscard]] std::expected<RegistryVersionRecord, std::string>
publish_to_registry(const std::filesystem::path& pkg_dir, const RegistryVersionRecord& metadata,
                    const std::filesystem::path& index_dir, bool dry_run,
                    argo::process::ProcessRunner& runner);

// Marks (or unmarks when `undo == true`) the exact `(pkg_name, version)` record's `yanked` flag
// and commits the index update.
[[nodiscard]] std::expected<void, std::string>
yank_in_registry(const std::filesystem::path& index_dir, std::string_view pkg_name,
                 std::string_view version, bool undo, argo::process::ProcessRunner& runner);

// PubGrub `DependencyProvider` backed directly by a local/synced Git Index directory.
// Optionally supports local package dependency overrides (e.g., for the root application).
class RegistryDependencyProvider final : public argo::pubgrub::DependencyProvider {
  public:
    explicit RegistryDependencyProvider(std::filesystem::path index_dir);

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

  private:
    [[nodiscard]] std::expected<const std::vector<RegistryVersionRecord>*, std::string>
    load_records(std::string_view package);

    std::filesystem::path index_dir_;
    std::map<std::string, std::vector<RegistryVersionRecord>, std::less<>> cache_;
    std::map<std::pair<std::string, argo::semver::Version>, std::vector<argo::pubgrub::Dependency>>
        local_deps_;
};

} // namespace argo::registry

// ---------------------------------------------------------------------------
// Implementation
// ---------------------------------------------------------------------------

namespace argo::registry {

namespace {

using argo::json::JsonValue;

struct TempPathGuard {
    std::filesystem::path path;
    bool active = true;

    ~TempPathGuard() {
        if (active && !path.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    }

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

[[nodiscard]] std::string trim_ascii(std::string_view sv) {
    while (!sv.empty() &&
           (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r' || sv.front() == '\n')) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() &&
           (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r' || sv.back() == '\n')) {
        sv.remove_suffix(1);
    }
    return std::string(sv);
}

[[nodiscard]] std::string_view strip_sha256_prefix(std::string_view cksum) noexcept {
    if (cksum.starts_with("sha256:")) {
        cksum.remove_prefix(7);
    }
    return cksum;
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

[[nodiscard]] bool is_ascii_letter(char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

[[nodiscard]] bool contains_unsafe_path_segment(std::string_view p) noexcept {
    if (p.empty() || p.front() == '/' || p.front() == '\\') {
        return true;
    }
    if (p.find('\0') != std::string_view::npos) {
        return true;
    }
    // Reject backslashes (POSIX tar paths use '/'; backslashes can smuggle separators or
    // UNC/device paths on Windows).
    if (p.find('\\') != std::string_view::npos) {
        return true;
    }
    // Reject Windows drive-letter prefixes such as `C:foo`, `C:/foo`, `a:/bar`.
    if (p.size() >= 2 && is_ascii_letter(p[0]) && p[1] == ':') {
        return true;
    }
    std::size_t pos = 0;
    while (pos <= p.size()) {
        std::size_t sep = p.find('/', pos);
        if (sep == std::string_view::npos) {
            sep = p.size();
        }
        const std::string_view seg = p.substr(pos, sep - pos);
        if (seg == "..") {
            return true;
        }
        if (seg.size() >= 2 && is_ascii_letter(seg[0]) && seg[1] == ':') {
            return true;
        }
        if (sep == p.size()) {
            break;
        }
        pos = sep + 1;
    }
    return false;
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

// ---------------------------------------------------------------------------
// Pure ISO C++23 deterministic POSIX ustar `.tar` + RFC 1952 `.gz` writer
// (RFC 1951 DEFLATE stored blocks + IEEE CRC-32; zero external dependencies).
// ---------------------------------------------------------------------------

constexpr auto kCrc32Table = []() noexcept {
    std::array<std::uint32_t, 256> table{};
    for (std::uint32_t i = 0; i < 256u; ++i) {
        std::uint32_t c = i;
        for (int k = 0; k < 8; ++k) {
            c = (c & 1u) != 0u ? (0xEDB88320u ^ (c >> 1u)) : (c >> 1u);
        }
        table[i] = c;
    }
    return table;
}();

[[nodiscard]] std::uint32_t crc32_ieee(std::string_view data) noexcept {
    std::uint32_t crc = 0xFFFFFFFFu;
    for (const char ch : data) {
        const auto b = static_cast<unsigned char>(ch);
        crc = kCrc32Table[(crc ^ b) & 0xFFu] ^ (crc >> 8u);
    }
    return crc ^ 0xFFFFFFFFu;
}

[[nodiscard]] bool write_octal_field(std::span<char> dst, std::uint64_t value) noexcept {
    if (dst.size() < 2) {
        return false;
    }
    const std::size_t digits = dst.size() - 1;
    dst[digits] = '\0';
    for (std::size_t i = digits; i > 0; --i) {
        dst[i - 1] = static_cast<char>('0' + static_cast<unsigned>(value & 7u));
        value >>= 3u;
    }
    return value == 0u;
}

[[nodiscard]] bool split_ustar_path(std::string_view full_path, std::string_view& prefix_out,
                                    std::string_view& name_out) noexcept {
    if (full_path.empty()) {
        return false;
    }
    if (full_path.size() <= 100u) {
        prefix_out = {};
        name_out = full_path;
        return true;
    }
    if (full_path.size() > 256u) {
        return false;
    }
    const std::size_t max_slash = std::min<std::size_t>(155u, full_path.size() - 1u);
    for (std::size_t i = max_slash; i > 0; --i) {
        if (full_path[i] == '/') {
            const std::size_t name_len = full_path.size() - (i + 1u);
            if (name_len > 0u && name_len <= 100u) {
                prefix_out = full_path.substr(0, i);
                name_out = full_path.substr(i + 1u);
                return true;
            }
        }
    }
    return false;
}

[[nodiscard]] std::expected<void, std::string>
append_ustar_file_entry(std::string& tar_bytes, std::string_view entry_path,
                        std::string_view content) {
    std::string_view prefix_part;
    std::string_view name_part;
    if (!split_ustar_path(entry_path, prefix_part, name_part)) {
        return std::unexpected(std::format(
            "path '{}' exceeds POSIX ustar path length limits (max 155 prefix + 100 name)",
            entry_path));
    }

    std::array<char, 512> hdr{};
    std::ranges::copy(name_part, hdr.begin());
    (void)write_octal_field(std::span<char>(hdr.data() + 100, 8), 0644u);
    (void)write_octal_field(std::span<char>(hdr.data() + 108, 8), 0u);
    (void)write_octal_field(std::span<char>(hdr.data() + 116, 8), 0u);
    if (!write_octal_field(std::span<char>(hdr.data() + 124, 12),
                           static_cast<std::uint64_t>(content.size()))) {
        return std::unexpected(
            std::format("file '{}' exceeds POSIX ustar 8 GiB size limit", entry_path));
    }
    (void)write_octal_field(std::span<char>(hdr.data() + 136, 12), 0u); // mtime = 0
    std::fill_n(hdr.data() + 148, 8, ' ');                              // checksum placeholder
    hdr[156] = '0';                                                     // regular file
    // POSIX ustar magic ("ustar\0") and version ("00").
    constexpr std::string_view kUstarMagic = "ustar";
    std::ranges::copy(kUstarMagic, hdr.begin() + 257);
    hdr[262] = '\0';
    hdr[263] = '0';
    hdr[264] = '0';
    // uname (265..296) and gname (297..328) stay all-NUL empty strings.
    (void)write_octal_field(std::span<char>(hdr.data() + 329, 8), 0u); // devmajor
    (void)write_octal_field(std::span<char>(hdr.data() + 337, 8), 0u); // devminor
    if (!prefix_part.empty()) {
        std::ranges::copy(prefix_part, hdr.begin() + 345);
    }

    std::uint32_t chksum = 0;
    for (const char ch : hdr) {
        chksum += static_cast<unsigned char>(ch);
    }
    for (int i = 5; i >= 0; --i) {
        hdr[148u + static_cast<std::size_t>(i)] = static_cast<char>('0' + (chksum & 7u));
        chksum >>= 3u;
    }
    hdr[154] = '\0';
    hdr[155] = ' ';

    tar_bytes.append(hdr.data(), hdr.size());
    tar_bytes.append(content.data(), content.size());
    const std::size_t rem = content.size() % 512u;
    if (rem != 0u) {
        tar_bytes.append(512u - rem, '\0');
    }
    return {};
}

[[nodiscard]] std::string wrap_rfc1952_gzip_stored(std::string_view raw) {
    const std::size_t num_blocks = (raw.size() / 65535u) + 1u;
    std::string out;
    out.reserve(10u + raw.size() + num_blocks * 5u + 8u);

    // RFC 1952 10-byte header: ID1=0x1f, ID2=0x8b, CM=8 (DEFLATE), FLG=0, MTIME=0, XFL=0, OS=0xff.
    constexpr std::array<unsigned char, 10> kGzipHeader = {
        0x1fu, 0x8bu, 0x08u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0xffu,
    };
    for (const unsigned char b : kGzipHeader) {
        out.push_back(static_cast<char>(b));
    }

    // RFC 1951 DEFLATE stored blocks (BTYPE=00), up to 65535 bytes each.
    std::size_t off = 0;
    do {
        const std::size_t remaining = raw.size() - off;
        const auto chunk_len =
            static_cast<std::uint16_t>(std::min<std::size_t>(65535u, remaining));
        const bool is_final = (off + chunk_len == raw.size());
        const auto nlen = static_cast<std::uint16_t>(~chunk_len);

        out.push_back(static_cast<char>(is_final ? 0x01u : 0x00u));
        out.push_back(static_cast<char>(chunk_len & 0xffu));
        out.push_back(static_cast<char>((chunk_len >> 8u) & 0xffu));
        out.push_back(static_cast<char>(nlen & 0xffu));
        out.push_back(static_cast<char>((nlen >> 8u) & 0xffu));
        if (chunk_len > 0u) {
            out.append(raw.data() + off, chunk_len);
        }
        off += chunk_len;
    } while (off < raw.size());

    // RFC 1952 trailer: IEEE CRC-32 (little-endian) + ISIZE mod 2^32 (little-endian).
    const std::uint32_t crc = crc32_ieee(raw);
    const auto isize = static_cast<std::uint32_t>(raw.size() & 0xFFFFFFFFu);
    auto append_u32_le = [&out](std::uint32_t v) {
        out.push_back(static_cast<char>(v & 0xffu));
        out.push_back(static_cast<char>((v >> 8u) & 0xffu));
        out.push_back(static_cast<char>((v >> 16u) & 0xffu));
        out.push_back(static_cast<char>((v >> 24u) & 0xffu));
    };
    append_u32_le(crc);
    append_u32_le(isize);
    return out;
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

[[nodiscard]] std::expected<argo::process::ProcessResult, std::string>
run_cmd(std::vector<std::string> args, std::optional<std::filesystem::path> working_dir,
        argo::process::ProcessRunner& runner) {
    argo::process::CommandSpec cmd;
    cmd.args = std::move(args);
    cmd.working_dir = std::move(working_dir);
    cmd.capture_output = true;
    cmd.capture_stderr_separately = true;
    auto res = runner.run(cmd);
    if (!res) {
        return std::unexpected(
            std::format("failed to launch '{}': {}", cmd.args.front(), res.error()));
    }
    if (res->exit_code != 0) {
        const std::string detail =
            trim_ascii(res->stderr_output.empty() ? res->output : res->stderr_output);
        return std::unexpected(std::format("'{}' exited with status {}: {}", cmd.args.front(),
                                           res->exit_code, detail));
    }
    return *res;
}

[[nodiscard]] std::expected<void, std::string>
git_commit_index_file(const std::filesystem::path& index_dir, const std::filesystem::path& rel_path,
                      std::string_view commit_msg, argo::process::ProcessRunner& runner) {
    if (auto add_res =
            run_cmd({"git", "-C", index_dir.string(), "add", "--", rel_path.generic_string()},
                    std::nullopt, runner);
        !add_res) {
        return std::unexpected(std::format("failed to stage index update: {}", add_res.error()));
    }

    // Check if git user.name is configured; provide a deterministic fallback if unset so
    // hermetic/CI environments succeed without mutating global git config.
    argo::process::CommandSpec cfg_cmd;
    cfg_cmd.args = {"git", "-C", index_dir.string(), "config", "--get", "user.name"};
    cfg_cmd.capture_output = true;
    cfg_cmd.capture_stderr_separately = true;
    const auto cfg_res = runner.run(cfg_cmd);
    const bool has_user =
        cfg_res.has_value() && cfg_res->exit_code == 0 &&
        !trim_ascii(cfg_res->stdout_output.empty() ? cfg_res->output : cfg_res->stdout_output)
             .empty();

    std::vector<std::string> commit_args = {"git", "-C", index_dir.string()};
    if (!has_user) {
        commit_args.push_back("-c");
        commit_args.push_back("user.name=argo");
        commit_args.push_back("-c");
        commit_args.push_back("user.email=argo@localhost");
    }
    commit_args.push_back("commit");
    commit_args.push_back("-m");
    commit_args.emplace_back(commit_msg);

    if (auto c_res = run_cmd(std::move(commit_args), std::nullopt, runner); !c_res) {
        return std::unexpected(std::format("failed to commit index update: {}", c_res.error()));
    }
    return {};
}

[[nodiscard]] bool should_exclude_entry(std::string_view filename) noexcept {
    if (filename == ".git" || filename == "target" || filename == ".argo" ||
        filename == ".DS_Store") {
        return true;
    }
    return filename.find(".tmp.") != std::string_view::npos ||
           filename.find(".argo-tmp-") != std::string_view::npos;
}

} // namespace

std::expected<std::filesystem::path, std::string> index_relative_path(std::string_view pkg_name) {
    if (pkg_name.empty()) {
        return std::unexpected("package name cannot be empty");
    }
    for (const char ch : pkg_name) {
        const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                        (ch >= '0' && ch <= '9') || ch == '-' || ch == '_';
        if (!ok) {
            return std::unexpected(
                std::format("invalid character '{}' in registry package name '{}'", ch, pkg_name));
        }
    }

    const std::string lower = to_lower_ascii(pkg_name);
    if (lower.size() == 1) {
        return std::filesystem::path("1") / lower;
    }
    if (lower.size() == 2) {
        return std::filesystem::path("2") / lower;
    }
    if (lower.size() == 3) {
        return std::filesystem::path("3") / lower.substr(0, 1) / lower;
    }
    return std::filesystem::path(lower.substr(0, 2)) / lower.substr(2, 2) / lower;
}

std::expected<RegistryVersionRecord, std::string> parse_index_record(std::string_view json_line) {
    auto parsed = argo::json::parse_json(json_line);
    if (!parsed) {
        return std::unexpected(parsed.error());
    }
    if (!parsed->is_object()) {
        return std::unexpected("registry index record must be a JSON object");
    }

    RegistryVersionRecord rec;

    const auto* name_v = parsed->find("name");
    if (name_v == nullptr || !name_v->is_string() || name_v->as_string()->empty()) {
        return std::unexpected("registry index record missing non-empty string 'name'");
    }
    rec.name = *name_v->as_string();

    const auto* vers_v = parsed->find("vers");
    if (vers_v == nullptr || !vers_v->is_string() || vers_v->as_string()->empty()) {
        return std::unexpected("registry index record missing non-empty string 'vers'");
    }
    rec.vers = *vers_v->as_string();

    if (const auto* desc_v = parsed->find("description"); desc_v != nullptr && !desc_v->is_null()) {
        if (!desc_v->is_string()) {
            return std::unexpected("registry index field 'description' must be a string");
        }
        rec.description = *desc_v->as_string();
    }

    if (const auto* lic_v = parsed->find("license"); lic_v != nullptr && !lic_v->is_null()) {
        if (!lic_v->is_string()) {
            return std::unexpected("registry index field 'license' must be a string");
        }
        rec.license = *lic_v->as_string();
    }

    if (const auto* cksum_v = parsed->find("cksum"); cksum_v != nullptr && !cksum_v->is_null()) {
        if (!cksum_v->is_string()) {
            return std::unexpected("registry index field 'cksum' must be a string");
        }
        rec.cksum = *cksum_v->as_string();
    }

    if (const auto* yanked_v = parsed->find("yanked"); yanked_v != nullptr) {
        if (!yanked_v->is_bool()) {
            return std::unexpected("registry index field 'yanked' must be a boolean");
        }
        rec.yanked = *yanked_v->as_bool();
    }

    if (const auto* src_v = parsed->find("source"); src_v != nullptr && !src_v->is_null()) {
        if (!src_v->is_object()) {
            return std::unexpected("registry index field 'source' must be an object");
        }
        const auto* type_v = src_v->find("type");
        if (type_v == nullptr || !type_v->is_string()) {
            return std::unexpected("registry index 'source.type' must be a string");
        }
        if (*type_v->as_string() == "tarball") {
            rec.source_kind = RegistrySourceKind::Tarball;
        } else if (*type_v->as_string() == "git") {
            rec.source_kind = RegistrySourceKind::Git;
            const auto* url_v = src_v->find("url");
            const auto* rev_v = src_v->find("rev");
            if (url_v == nullptr || !url_v->is_string() || url_v->as_string()->empty()) {
                return std::unexpected("git registry source requires non-empty 'url'");
            }
            if (rev_v == nullptr || !rev_v->is_string() || rev_v->as_string()->empty()) {
                return std::unexpected("git registry source requires non-empty 'rev'");
            }
            rec.git_url = *url_v->as_string();
            rec.git_rev = *rev_v->as_string();
        } else {
            return std::unexpected(
                std::format("unsupported registry source type '{}'", *type_v->as_string()));
        }
    }

    if (const auto* deps_v = parsed->find("deps"); deps_v != nullptr) {
        if (!deps_v->is_array()) {
            return std::unexpected("registry index field 'deps' must be an array");
        }
        for (const auto& elem : *deps_v->as_array()) {
            if (!elem.is_object()) {
                return std::unexpected("registry dependency entry must be an object");
            }
            RegistryDep dep;
            const auto* dname = elem.find("name");
            const auto* dreq = elem.find("req");
            if (dname == nullptr || !dname->is_string() || dname->as_string()->empty()) {
                return std::unexpected("registry dependency missing string 'name'");
            }
            if (dreq == nullptr || !dreq->is_string() || dreq->as_string()->empty()) {
                return std::unexpected("registry dependency missing string 'req'");
            }
            dep.name = *dname->as_string();
            dep.req = *dreq->as_string();
            if (const auto* dkind = elem.find("kind"); dkind != nullptr && !dkind->is_null()) {
                if (!dkind->is_string()) {
                    return std::unexpected("registry dependency 'kind' must be a string");
                }
                dep.kind = *dkind->as_string();
            }
            if (const auto* dpkg = elem.find("package"); dpkg != nullptr && !dpkg->is_null()) {
                if (!dpkg->is_string()) {
                    return std::unexpected("registry dependency 'package' must be string or null");
                }
                dep.package = *dpkg->as_string();
            }
            rec.deps.push_back(std::move(dep));
        }
    }

    return rec;
}

std::expected<std::vector<RegistryVersionRecord>, std::string>
parse_index_lines(std::string_view content) {
    std::vector<RegistryVersionRecord> records;
    std::size_t line_no = 0;
    std::size_t pos = 0;
    while (pos <= content.size()) {
        ++line_no;
        const auto nl = content.find('\n', pos);
        const auto raw_line =
            (nl == std::string_view::npos) ? content.substr(pos) : content.substr(pos, nl - pos);
        const std::string line = trim_ascii(raw_line);
        if (!line.empty()) {
            auto rec = parse_index_record(line);
            if (!rec) {
                return std::unexpected(std::format("index line {}: {}", line_no, rec.error()));
            }
            records.push_back(std::move(*rec));
        }
        if (nl == std::string_view::npos) {
            break;
        }
        pos = nl + 1;
    }
    return records;
}

std::string serialize_index_record(const RegistryVersionRecord& record) {
    JsonValue::Object obj;
    obj.emplace("name", JsonValue{record.name});
    obj.emplace("vers", JsonValue{record.vers});
    obj.emplace("description", JsonValue{record.description});
    if (!record.license.empty()) {
        obj.emplace("license", JsonValue{record.license});
    }
    obj.emplace("cksum", JsonValue{record.cksum});
    obj.emplace("yanked", JsonValue{record.yanked});

    JsonValue::Object src_obj;
    if (record.source_kind == RegistrySourceKind::Git) {
        src_obj.emplace("type", JsonValue{"git"});
        src_obj.emplace("url", JsonValue{record.git_url});
        src_obj.emplace("rev", JsonValue{record.git_rev});
    } else {
        src_obj.emplace("type", JsonValue{"tarball"});
    }
    obj.emplace("source", JsonValue{std::move(src_obj)});

    JsonValue::Array deps_arr;
    deps_arr.reserve(record.deps.size());
    for (const auto& dep : record.deps) {
        JsonValue::Object dep_obj;
        dep_obj.emplace("name", JsonValue{dep.name});
        dep_obj.emplace("req", JsonValue{dep.req});
        dep_obj.emplace("kind", JsonValue{dep.kind.empty() ? std::string("normal") : dep.kind});
        if (dep.package.empty()) {
            dep_obj.emplace("package", JsonValue{nullptr});
        } else {
            dep_obj.emplace("package", JsonValue{dep.package});
        }
        deps_arr.emplace_back(std::move(dep_obj));
    }
    obj.emplace("deps", JsonValue{std::move(deps_arr)});

    return argo::json::serialize_json(JsonValue{std::move(obj)}, /*pretty=*/false);
}

std::string serialize_index_lines(std::span<const RegistryVersionRecord> records) {
    std::string out;
    for (const auto& rec : records) {
        out += serialize_index_record(rec);
        out.push_back('\n');
    }
    return out;
}

std::filesystem::path file_url_to_path(std::string_view url_or_path) {
    std::string_view sv = url_or_path;
    if (sv.starts_with("file://")) {
        sv.remove_prefix(7);
        if (sv.starts_with("localhost/")) {
            sv.remove_prefix(9); // keep leading '/'
        }
        // Normalize Windows drive-letter URLs: `file:///C:/foo` -> `C:/foo`.
        if (sv.size() >= 3 && sv[0] == '/' && is_ascii_letter(sv[1]) && sv[2] == ':') {
            sv.remove_prefix(1);
        }
    }
    return std::filesystem::path(sv);
}

std::expected<PackedTarball, std::string>
pack_deterministic_tarball(const std::filesystem::path& pkg_dir, std::string_view name,
                           std::string_view version, const std::filesystem::path& output_tar_gz,
                           argo::process::ProcessRunner& runner) {
    (void)runner;
    if (!is_safe_pkg_token(name)) {
        return std::unexpected(std::format("invalid package name '{}' for tarball", name));
    }
    if (!is_safe_pkg_token(version)) {
        return std::unexpected(std::format("invalid version '{}' for tarball", version));
    }
    const auto is_dir = argo::fs::is_directory(pkg_dir);
    if (!is_dir) {
        return std::unexpected(is_dir.error());
    }
    if (!*is_dir) {
        return std::unexpected(
            std::format("package directory '{}' does not exist", pkg_dir.string()));
    }

    // Collect regular files deterministically, excluding VCS/build/temp artifacts.
    std::vector<std::pair<std::string, std::filesystem::path>> entries;
    std::error_code ec;
    for (std::filesystem::recursive_directory_iterator it(pkg_dir, ec), end; it != end && !ec;
         it.increment(ec)) {
        const std::string fname = it->path().filename().string();
        if (should_exclude_entry(fname)) {
            if (it->is_directory(ec) && !ec) {
                it.disable_recursion_pending();
            }
            ec.clear();
            continue;
        }
        std::error_code entry_ec;
        if (!it->is_regular_file(entry_ec) || entry_ec) {
            continue;
        }
        const auto rel = std::filesystem::relative(it->path(), pkg_dir, entry_ec);
        if (entry_ec) {
            return std::unexpected(std::format("failed to relativize '{}': {}", it->path().string(),
                                               entry_ec.message()));
        }
        const std::string posix_rel = rel.generic_string();
        if (posix_rel.find('\n') != std::string::npos ||
            posix_rel.find('\r') != std::string::npos) {
            return std::unexpected(
                std::format("unsupported newline in packaged filename '{}'", posix_rel));
        }
        entries.emplace_back(posix_rel, it->path());
    }
    if (ec) {
        return std::unexpected(
            std::format("failed to scan '{}': {}", pkg_dir.string(), ec.message()));
    }
    if (entries.empty()) {
        return std::unexpected(std::format("no packageable files found in '{}'", pkg_dir.string()));
    }
    std::ranges::sort(entries, [](const auto& a, const auto& b) { return a.first < b.first; });

    // Build deterministic POSIX ustar stream in memory.
    std::string tar_bytes;
    const std::string root_prefix = std::format("{}-{}/", name, version);
    for (const auto& [posix_rel, full_path] : entries) {
        const auto content = argo::fs::read_text_file(full_path);
        if (!content) {
            return std::unexpected(
                std::format("failed to read '{}': {}", full_path.string(), content.error()));
        }
        const std::string archive_path = root_prefix + posix_rel;
        if (auto app = append_ustar_file_entry(tar_bytes, archive_path, *content); !app) {
            return std::unexpected(app.error());
        }
    }
    // Two 512-byte zero EOF blocks per POSIX ustar.
    tar_bytes.append(1024u, '\0');

    const std::string gzip_bytes = wrap_rfc1952_gzip_stored(tar_bytes);
    std::string digest = argo::sha256::sha256_hex(gzip_bytes);

    if (const auto parent = output_tar_gz.parent_path(); !parent.empty()) {
        if (auto mk = argo::fs::create_directories(parent); !mk) {
            return std::unexpected(mk.error());
        }
    }

    const auto tmp_gz = unique_sibling_tmp(output_tar_gz, "pack.tar.gz");
    TempPathGuard gz_guard{tmp_gz};
    if (auto w = argo::fs::write_text_file(tmp_gz, gzip_bytes); !w) {
        return std::unexpected(w.error());
    }

    std::error_code ren_ec;
    rename_with_retry(tmp_gz, output_tar_gz, ren_ec);
    if (ren_ec) {
        return std::unexpected(std::format("failed to commit tarball '{}': {}",
                                           output_tar_gz.string(), ren_ec.message()));
    }
    gz_guard.release();

    return PackedTarball{output_tar_gz, std::move(digest)};
}

std::expected<std::filesystem::path, std::string>
extract_verified_tarball(const std::filesystem::path& tarball_path, std::string_view expected_cksum,
                         const std::filesystem::path& dest_dir,
                         argo::process::ProcessRunner& runner) {
    const std::string_view norm_expected = strip_sha256_prefix(expected_cksum);
    if (norm_expected.empty()) {
        return std::unexpected("expected SHA-256 checksum cannot be empty");
    }

    // Step 1: Enforce SHA-256 checksum BEFORE inspecting or extracting archive.
    const auto actual_cksum = argo::sha256::sha256_file(tarball_path);
    if (!actual_cksum) {
        return std::unexpected(std::format("failed to hash archive '{}': {}", tarball_path.string(),
                                           actual_cksum.error()));
    }
    if (*actual_cksum != to_lower_ascii(norm_expected)) {
        return std::unexpected(
            std::format("SHA-256 checksum mismatch for '{}': expected '{}', got '{}'",
                        tarball_path.string(), norm_expected, *actual_cksum));
    }

    // Step 2: Validate every archive entry path via `tar -tzf`.
    const auto list_res = run_cmd({"tar", "-tzf", tarball_path.string()}, std::nullopt, runner);
    if (!list_res) {
        return std::unexpected(std::format("failed to list tarball entries: {}", list_res.error()));
    }

    const std::string& list_out =
        list_res->stdout_output.empty() ? list_res->output : list_res->stdout_output;
    std::size_t entry_count = 0;
    std::optional<std::string> single_top_dir;
    bool all_share_top_dir = true;

    std::size_t pos = 0;
    while (pos <= list_out.size()) {
        const auto nl = list_out.find('\n', pos);
        std::string_view line = (nl == std::string_view::npos)
                                    ? std::string_view(list_out).substr(pos)
                                    : std::string_view(list_out).substr(pos, nl - pos);
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        if (!line.empty()) {
            ++entry_count;
            if (contains_unsafe_path_segment(line)) {
                return std::unexpected(std::format(
                    "unsafe archive entry '{}' in '{}': absolute paths and '..' are forbidden",
                    line, tarball_path.string()));
            }
            const auto slash = line.find('/');
            if (slash == std::string_view::npos) {
                all_share_top_dir = false;
            } else {
                const std::string top(line.substr(0, slash));
                if (top.empty() || top == ".") {
                    all_share_top_dir = false;
                } else if (!single_top_dir.has_value()) {
                    single_top_dir = top;
                } else if (*single_top_dir != top) {
                    all_share_top_dir = false;
                }
            }
        }
        if (nl == std::string_view::npos) {
            break;
        }
        pos = nl + 1;
    }

    if (entry_count == 0) {
        return std::unexpected(
            std::format("archive '{}' contains no entries", tarball_path.string()));
    }

    // Step 3: Validate symlinks/hardlinks & forbid special device nodes via `tar -tvzf`.
    const auto verbose_res = run_cmd({"tar", "-tvzf", tarball_path.string()}, std::nullopt, runner);
    if (!verbose_res) {
        return std::unexpected(
            std::format("failed to inspect tarball metadata: {}", verbose_res.error()));
    }
    const std::string& v_out =
        verbose_res->stdout_output.empty() ? verbose_res->output : verbose_res->stdout_output;
    pos = 0;
    while (pos <= v_out.size()) {
        const auto nl = v_out.find('\n', pos);
        std::string_view line = (nl == std::string_view::npos)
                                    ? std::string_view(v_out).substr(pos)
                                    : std::string_view(v_out).substr(pos, nl - pos);
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        if (!line.empty()) {
            const char type_char = line.front();
            if (type_char == 'l') {
                const auto arrow = line.find(" -> ");
                if (arrow == std::string_view::npos) {
                    return std::unexpected(
                        std::format("malformed symlink entry in '{}'", tarball_path.string()));
                }
                const std::string_view target = line.substr(arrow + 4);
                if (contains_unsafe_path_segment(target)) {
                    return std::unexpected(std::format(
                        "unsafe symlink target '{}' in '{}': absolute paths and '..' are forbidden",
                        target, tarball_path.string()));
                }
            } else if (type_char == 'h') {
                const auto link_to = line.find(" link to ");
                if (link_to == std::string_view::npos) {
                    return std::unexpected(
                        std::format("malformed hardlink entry in '{}'", tarball_path.string()));
                }
                const std::string_view target = line.substr(link_to + 9);
                if (contains_unsafe_path_segment(target)) {
                    return std::unexpected(std::format(
                        "unsafe hardlink target '{}' in '{}': absolute paths and '..' are "
                        "forbidden",
                        target, tarball_path.string()));
                }
            } else if (type_char == 'b' || type_char == 'c' || type_char == 'p') {
                return std::unexpected(
                    std::format("unsupported special file entry in '{}'", tarball_path.string()));
            }
        }
        if (nl == std::string_view::npos) {
            break;
        }
        pos = nl + 1;
    }

    // Step 4: Extract into a unique staging directory and atomically commit to `dest_dir`.
    if (const auto parent = dest_dir.parent_path(); !parent.empty()) {
        if (auto mk = argo::fs::create_directories(parent); !mk) {
            return std::unexpected(mk.error());
        }
    }
    const auto tmp_dir = unique_sibling_tmp(dest_dir, "extract-tmp");
    TempPathGuard guard{tmp_dir};
    if (auto mk = argo::fs::create_directories(tmp_dir); !mk) {
        return std::unexpected(mk.error());
    }

    std::vector<std::string> extract_args = {
        "tar", "-xzf", tarball_path.string(), "-C", tmp_dir.string(),
    };
#ifndef _WIN32
    extract_args.push_back("--no-same-owner");
    extract_args.push_back("--no-same-permissions");
#endif
    if (auto ex_res = run_cmd(std::move(extract_args), std::nullopt, runner); !ex_res) {
        return std::unexpected(std::format("failed to extract tarball: {}", ex_res.error()));
    }

    std::filesystem::path move_src = tmp_dir;
    if (all_share_top_dir && single_top_dir.has_value()) {
        const auto candidate = tmp_dir / *single_top_dir;
        const auto cand_dir = argo::fs::is_directory(candidate);
        if (cand_dir.has_value() && *cand_dir) {
            move_src = candidate;
        }
    }

    std::error_code rm_dest_ec;
    std::filesystem::remove_all(dest_dir, rm_dest_ec);

    std::error_code ren_ec;
    rename_with_retry(move_src, dest_dir, ren_ec);
    if (ren_ec) {
        return std::unexpected(std::format("failed to commit extracted directory '{}': {}",
                                           dest_dir.string(), ren_ec.message()));
    }
    if (move_src == tmp_dir) {
        guard.release();
    }
    return dest_dir;
}

std::expected<std::filesystem::path, std::string>
sync_registry_index(std::string_view index_url, const std::filesystem::path& cache_root,
                    bool offline, argo::process::ProcessRunner& runner) {
    if (index_url.empty()) {
        return std::unexpected("registry index URL cannot be empty");
    }
    const std::string reg_hash = argo::sha256::sha256_hex(index_url).substr(0, 16);
    const std::filesystem::path index_dir = cache_root / "registry" / "index" / reg_hash;

    const auto existing = argo::fs::is_directory(index_dir);
    if (!existing) {
        return std::unexpected(existing.error());
    }

    if (*existing) {
        if (!offline) {
            if (auto f = run_cmd({"git", "-C", index_dir.string(), "fetch", "--quiet", "origin"},
                                 std::nullopt, runner);
                !f) {
                return std::unexpected(
                    std::format("failed to fetch registry index '{}': {}", index_url, f.error()));
            }
            if (auto r = run_cmd(
                    {"git", "-C", index_dir.string(), "reset", "--hard", "--quiet", "FETCH_HEAD"},
                    std::nullopt, runner);
                !r) {
                return std::unexpected(
                    std::format("failed to update registry index '{}': {}", index_url, r.error()));
            }
        }
        return index_dir;
    }

    if (offline) {
        return std::unexpected(
            std::format("cannot clone registry index '{}' in offline mode (no cached index at "
                        "'{}')",
                        index_url, index_dir.string()));
    }

    if (auto mk = argo::fs::create_directories(index_dir.parent_path()); !mk) {
        return std::unexpected(mk.error());
    }
    const auto tmp_dir = unique_sibling_tmp(index_dir, "index-tmp");
    TempPathGuard guard{tmp_dir};

    if (auto cl = run_cmd({"git", "clone", "--", std::string(index_url), tmp_dir.string()},
                          std::nullopt, runner);
        !cl) {
        return std::unexpected(
            std::format("failed to clone registry index '{}': {}", index_url, cl.error()));
    }

    std::error_code ex_ec;
    if (std::filesystem::exists(tmp_dir, ex_ec) && !ex_ec) {
        std::error_code ren_ec;
        rename_with_retry(tmp_dir, index_dir, ren_ec);
        if (ren_ec) {
            return std::unexpected(std::format("failed to commit registry index '{}': {}",
                                               index_dir.string(), ren_ec.message()));
        }
        guard.release();
    }
    return index_dir;
}

std::expected<RegistryConfig, std::string>
read_registry_config(const std::filesystem::path& index_dir) {
    const auto cfg_path = index_dir / "config.json";
    auto raw = argo::fs::read_text_file(cfg_path);
    if (!raw) {
        return std::unexpected(
            std::format("failed to read registry config '{}': {}", cfg_path.string(), raw.error()));
    }
    auto parsed = argo::json::parse_json(*raw);
    if (!parsed) {
        return std::unexpected(
            std::format("invalid registry config '{}': {}", cfg_path.string(), parsed.error()));
    }
    if (!parsed->is_object()) {
        return std::unexpected(
            std::format("registry config '{}' must be a JSON object", cfg_path.string()));
    }

    RegistryConfig cfg;
    if (const auto* dl_v = parsed->find("dl"); dl_v != nullptr && !dl_v->is_null()) {
        if (!dl_v->is_string()) {
            return std::unexpected("registry config field 'dl' must be a string");
        }
        cfg.dl = *dl_v->as_string();
    }
    if (const auto* api_v = parsed->find("api"); api_v != nullptr && !api_v->is_null()) {
        if (!api_v->is_string()) {
            return std::unexpected("registry config field 'api' must be a string");
        }
        cfg.api = *api_v->as_string();
    }
    return cfg;
}

std::expected<std::vector<RegistryVersionRecord>, std::string>
lookup_registry_package(const std::filesystem::path& index_dir, std::string_view pkg_name) {
    const auto rel = index_relative_path(pkg_name);
    if (!rel) {
        return std::unexpected(rel.error());
    }
    const auto file_path = index_dir / *rel;
    const auto ex = argo::fs::exists(file_path);
    if (!ex) {
        return std::unexpected(ex.error());
    }
    if (!*ex) {
        return std::vector<RegistryVersionRecord>{};
    }
    auto content = argo::fs::read_text_file(file_path);
    if (!content) {
        return std::unexpected(content.error());
    }
    return parse_index_lines(*content);
}

std::expected<std::vector<SearchHit>, std::string>
search_registry(const std::filesystem::path& index_dir, std::string_view query, std::size_t limit) {
    const auto is_dir = argo::fs::is_directory(index_dir);
    if (!is_dir) {
        return std::unexpected(is_dir.error());
    }
    if (!*is_dir) {
        return std::unexpected(
            std::format("registry index directory '{}' does not exist", index_dir.string()));
    }

    const std::string needle = to_lower_ascii(query);
    std::vector<SearchHit> hits;
    std::error_code ec;
    for (std::filesystem::recursive_directory_iterator it(index_dir, ec), end; it != end && !ec;
         it.increment(ec)) {
        const std::string fname = it->path().filename().string();
        if (fname == ".git") {
            it.disable_recursion_pending();
            continue;
        }
        std::error_code entry_ec;
        if (!it->is_regular_file(entry_ec) || entry_ec) {
            continue;
        }
        if (it->path().parent_path() == index_dir && fname == "config.json") {
            continue;
        }
        auto content = argo::fs::read_text_file(it->path());
        if (!content) {
            return std::unexpected(content.error());
        }
        auto records = parse_index_lines(*content);
        if (!records) {
            return std::unexpected(std::format("failed to parse index file '{}': {}",
                                               it->path().string(), records.error()));
        }

        const RegistryVersionRecord* best = nullptr;
        argo::semver::Version best_ver;
        for (const auto& rec : *records) {
            if (rec.yanked) {
                continue;
            }
            const auto parsed_v = argo::semver::parse_version(rec.vers);
            if (!parsed_v) {
                continue;
            }
            if (best == nullptr || *parsed_v > best_ver) {
                best = &rec;
                best_ver = *parsed_v;
            }
        }
        if (best == nullptr) {
            continue;
        }

        const bool matched = needle.empty() || to_lower_ascii(best->name).contains(needle) ||
                             to_lower_ascii(best->description).contains(needle);
        if (matched) {
            hits.push_back(SearchHit{best->name, best->vers, best->description});
        }
    }
    if (ec) {
        return std::unexpected(std::format("failed to scan registry index '{}': {}",
                                           index_dir.string(), ec.message()));
    }

    std::ranges::sort(hits, [](const SearchHit& a, const SearchHit& b) { return a.name < b.name; });
    if (limit > 0 && hits.size() > limit) {
        hits.resize(limit);
    }
    return hits;
}

std::expected<std::filesystem::path, std::string>
fetch_registry_package(const std::filesystem::path& index_dir, const RegistryVersionRecord& record,
                       const std::filesystem::path& cache_root, bool offline,
                       argo::process::ProcessRunner& runner) {
    if (record.source_kind == RegistrySourceKind::Git) {
        argo::git_source::GitSpec spec;
        spec.url = record.git_url;
        spec.rev = record.git_rev;
        auto checkout =
            argo::git_source::fetch_git_dependency(record.name, spec, cache_root, offline, runner);
        if (!checkout) {
            return std::unexpected(checkout.error());
        }
        return checkout->checkout_dir;
    }

    if (!is_safe_pkg_token(record.name) || !is_safe_pkg_token(record.vers)) {
        return std::unexpected(
            std::format("invalid package/version '{}-{}'", record.name, record.vers));
    }
    const std::string_view expected_cksum = strip_sha256_prefix(record.cksum);
    if (expected_cksum.empty()) {
        return std::unexpected(std::format("registry record '{} {}' is missing SHA-256 checksum",
                                           record.name, record.vers));
    }

    const std::string reg_hash =
        argo::sha256::sha256_hex(index_dir.lexically_normal().string()).substr(0, 16);
    const std::string pkg_key = std::format("{}-{}", record.name, record.vers);
    const std::filesystem::path tarball_cache =
        cache_root / "registry" / "cache" / reg_hash / (pkg_key + ".tar.gz");
    const std::filesystem::path src_dir = cache_root / "registry" / "src" / reg_hash / pkg_key;

    const auto cached_tar_exists = argo::fs::exists(tarball_cache);
    if (!cached_tar_exists) {
        return std::unexpected(cached_tar_exists.error());
    }

    if (*cached_tar_exists) {
        // Spec §4: ALWAYS verify checksum on cached tarballs before reusing.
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
        return extract_verified_tarball(tarball_cache, expected_cksum, src_dir, runner);
    }

    // Download or copy tarball into cache.
    const auto cfg = read_registry_config(index_dir);
    if (!cfg) {
        return std::unexpected(cfg.error());
    }
    if (cfg->dl.empty()) {
        return std::unexpected("registry config.json does not specify a 'dl' download URL");
    }

    std::string dl_url = replace_all(cfg->dl, "{crate}", record.name);
    dl_url = replace_all(dl_url, "{version}", record.vers);

    if (auto mk = argo::fs::create_directories(tarball_cache.parent_path()); !mk) {
        return std::unexpected(mk.error());
    }
    const auto tmp_dl = unique_sibling_tmp(tarball_cache, "dl-tmp");
    TempPathGuard dl_guard{tmp_dl};

    if (dl_url.starts_with("http://") || dl_url.starts_with("https://")) {
        if (offline) {
            return std::unexpected(std::format("cannot download '{}' in offline mode", dl_url));
        }
        if (auto c_res = run_cmd({"curl", "-fsSL", "--output", tmp_dl.string(), "--", dl_url},
                                 std::nullopt, runner);
            !c_res) {
            return std::unexpected(
                std::format("failed to download '{}': {}", dl_url, c_res.error()));
        }
    } else {
        const std::filesystem::path local_src = file_url_to_path(dl_url);
        std::error_code cp_ec;
        std::filesystem::copy_file(local_src, tmp_dl,
                                   std::filesystem::copy_options::overwrite_existing, cp_ec);
        if (cp_ec) {
            return std::unexpected(std::format("failed to copy package tarball '{}': {}",
                                               local_src.string(), cp_ec.message()));
        }
    }

    // Verify checksum before committing downloaded tarball to cache.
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

    return extract_verified_tarball(tarball_cache, expected_cksum, src_dir, runner);
}

std::expected<RegistryVersionRecord, std::string>
publish_to_registry(const std::filesystem::path& pkg_dir, const RegistryVersionRecord& metadata,
                    const std::filesystem::path& index_dir, bool dry_run,
                    argo::process::ProcessRunner& runner) {
    if (!is_safe_pkg_token(metadata.name)) {
        return std::unexpected(std::format("invalid package name '{}'", metadata.name));
    }
    if (auto pv = argo::semver::parse_version(metadata.vers); !pv) {
        return std::unexpected(
            std::format("invalid package version '{}': {}", metadata.vers, pv.error()));
    }

    const auto rel = index_relative_path(metadata.name);
    if (!rel) {
        return std::unexpected(rel.error());
    }

    auto existing = lookup_registry_package(index_dir, metadata.name);
    if (!existing) {
        return std::unexpected(existing.error());
    }
    for (const auto& rec : *existing) {
        if (rec.vers == metadata.vers) {
            return std::unexpected(
                std::format("package '{}' version '{}' is already published in registry",
                            metadata.name, metadata.vers));
        }
    }

    const auto cfg = read_registry_config(index_dir);
    if (!cfg) {
        return std::unexpected(cfg.error());
    }

    std::filesystem::path target_tarball;
    TempPathGuard dry_guard;
    if (dry_run) {
        std::error_code tmp_ec;
        const auto tmp_base = std::filesystem::temp_directory_path(tmp_ec);
        if (tmp_ec) {
            return std::unexpected(
                std::format("failed to resolve temp directory: {}", tmp_ec.message()));
        }
        target_tarball = unique_sibling_tmp(
            tmp_base / std::format("{}-{}.tar.gz", metadata.name, metadata.vers), "dryrun");
        dry_guard.path = target_tarball;
    } else {
        if (cfg->dl.empty()) {
            return std::unexpected("registry config.json missing 'dl' path for tarball publish");
        }
        std::string dl_dest = replace_all(cfg->dl, "{crate}", metadata.name);
        dl_dest = replace_all(dl_dest, "{version}", metadata.vers);
        if (dl_dest.starts_with("http://") || dl_dest.starts_with("https://")) {
            return std::unexpected(
                std::format("cannot directly write tarball to remote URL '{}'", dl_dest));
        }
        target_tarball = file_url_to_path(dl_dest);
    }

    auto packed =
        pack_deterministic_tarball(pkg_dir, metadata.name, metadata.vers, target_tarball, runner);
    if (!packed) {
        return std::unexpected(packed.error());
    }

    RegistryVersionRecord final_rec = metadata;
    final_rec.cksum = packed->sha256_hex;
    final_rec.source_kind = RegistrySourceKind::Tarball;
    final_rec.yanked = false;

    if (dry_run) {
        return final_rec;
    }

    existing->push_back(final_rec);
    const std::filesystem::path index_file = index_dir / *rel;
    if (auto mk = argo::fs::create_directories(index_file.parent_path()); !mk) {
        return std::unexpected(mk.error());
    }
    if (auto w = argo::fs::write_text_file_atomic(index_file, serialize_index_lines(*existing));
        !w) {
        return std::unexpected(w.error());
    }

    if (auto cm = git_commit_index_file(
            index_dir, *rel, std::format("Publish {} {}", final_rec.name, final_rec.vers), runner);
        !cm) {
        return std::unexpected(cm.error());
    }

    return final_rec;
}

std::expected<void, std::string> yank_in_registry(const std::filesystem::path& index_dir,
                                                  std::string_view pkg_name,
                                                  std::string_view version, bool undo,
                                                  argo::process::ProcessRunner& runner) {
    const auto rel = index_relative_path(pkg_name);
    if (!rel) {
        return std::unexpected(rel.error());
    }
    auto records = lookup_registry_package(index_dir, pkg_name);
    if (!records) {
        return std::unexpected(records.error());
    }
    bool found = false;
    for (auto& rec : *records) {
        if (rec.vers == version) {
            rec.yanked = !undo;
            found = true;
            break;
        }
    }
    if (!found) {
        return std::unexpected(
            std::format("package '{}' version '{}' not found in registry", pkg_name, version));
    }

    const std::filesystem::path index_file = index_dir / *rel;
    if (auto w = argo::fs::write_text_file_atomic(index_file, serialize_index_lines(*records));
        !w) {
        return std::unexpected(w.error());
    }

    const std::string action = undo ? "Unyank" : "Yank";
    if (auto cm = git_commit_index_file(index_dir, *rel,
                                        std::format("{} {} {}", action, pkg_name, version), runner);
        !cm) {
        return std::unexpected(cm.error());
    }
    return {};
}

// ---------------------------------------------------------------------------
// RegistryDependencyProvider
// ---------------------------------------------------------------------------

RegistryDependencyProvider::RegistryDependencyProvider(std::filesystem::path index_dir)
    : index_dir_(std::move(index_dir)) {}

void RegistryDependencyProvider::set_local_dependencies(
    std::string package, argo::semver::Version version,
    std::vector<argo::pubgrub::Dependency> deps) {
    local_deps_.insert_or_assign(std::make_pair(std::move(package), std::move(version)),
                                 std::move(deps));
}

std::expected<const std::vector<RegistryVersionRecord>*, std::string>
RegistryDependencyProvider::load_records(std::string_view package) {
    if (const auto it = cache_.find(package); it != cache_.end()) {
        return &it->second;
    }
    auto loaded = lookup_registry_package(index_dir_, package);
    if (!loaded) {
        return std::unexpected(loaded.error());
    }
    auto [it, _] = cache_.emplace(std::string(package), std::move(*loaded));
    return &it->second;
}

argo::semver::VersionSet
RegistryDependencyProvider::requirement_to_version_set(std::string_view package,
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
RegistryDependencyProvider::list_versions(std::string_view package) {
    auto recs = load_records(package);
    if (!recs) {
        return std::unexpected(recs.error());
    }
    std::vector<argo::pubgrub::PackageSummary> summaries;
    summaries.reserve((*recs)->size());
    for (const auto& rec : **recs) {
        auto parsed_v = argo::semver::parse_version(rec.vers);
        if (!parsed_v) {
            return std::unexpected(std::format("invalid version '{}' in index for '{}': {}",
                                               rec.vers, package, parsed_v.error()));
        }
        summaries.push_back(argo::pubgrub::PackageSummary{std::move(*parsed_v), rec.yanked});
    }
    return summaries;
}

std::expected<std::vector<argo::pubgrub::Dependency>, std::string>
RegistryDependencyProvider::dependencies(std::string_view package,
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
                continue; // Never leak dev/build dependencies to dependents.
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
    return std::unexpected(
        std::format("version '{}' of '{}' not found in registry", version.to_string(), package));
}

} // namespace argo::registry
