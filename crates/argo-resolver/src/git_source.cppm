export module argo.git_source;

import std;
import argo.fs;
import argo.process;
import argo.sha256;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.git_source`)
// Fast shallow Git dependency caching, commit resolution, and atomic clean
// detached checkout. Uses explicit argv invocations via `ProcessRunner`
// (zero shell injection).
// ---------------------------------------------------------------------------

export namespace argo::git_source {

struct GitSpec {
    std::string url = {};
    std::string tag = {};
    std::string branch = {};
    std::string rev = {};

    [[nodiscard]] bool operator==(const GitSpec& other) const noexcept = default;
};

struct GitCheckout {
    std::filesystem::path checkout_dir = {};
    std::string resolved_rev = {};

    [[nodiscard]] bool operator==(const GitCheckout& other) const noexcept = default;
};

// Resolves Argo's global cache root directory with precedence:
// - POSIX:   `override_root` -> `$ARGO_CACHE_DIR` -> `$XDG_CACHE_HOME/argo` -> `$HOME/.cache/argo`
//            -> temp dir.
// - Windows: `override_root` -> `%ARGO_CACHE_DIR%` -> `%LOCALAPPDATA%\argo\cache`
//            -> `%USERPROFILE%\.argo\cache` -> temp dir.
[[nodiscard]] std::filesystem::path
resolve_cache_root(const std::filesystem::path& override_root = {});

// Sanitizes a package/source name for safe use as a single cache directory path component.
[[nodiscard]] std::string sanitize_cache_name(std::string_view name);

// Removes any stale `.gitdb-tmp-*` or `.checkout-tmp-*` directories left behind by
// interrupted git fetches under `<cache_root>/git/{db,checkouts}`.
void cleanup_stale_git_temps(const std::filesystem::path& cache_root = {});

// Fetches (or reuses from local shallow bare cache) a Git dependency and materializes a
// clean detached checkout at `<cache_root>/git/checkouts/<name>-<url_hash16>/<rev_prefix12>`.
//
// Performance:
// - Uses targeted `--depth=1 --no-tags` fetches for tags, branches, and HEAD (turning
//   350MB full mirrors like `nlohmann/json` into ~2MB shallow fetches).
// - Skips network entirely on cache hits for already-cached immutable tags and revs.
// - Falls back cleanly to partial (`--filter=blob:none`) or full fetch only when fetching
//   an unadvertised arbitrary commit SHA.
[[nodiscard]] std::expected<GitCheckout, std::string>
fetch_git_dependency(std::string_view name, const GitSpec& spec,
                     const std::filesystem::path& cache_root, bool offline,
                     argo::process::ProcessRunner& runner);

} // namespace argo::git_source

// ---------------------------------------------------------------------------
// Implementation
// ---------------------------------------------------------------------------

namespace argo::git_source {

namespace {

[[nodiscard]] std::string trim_line_endings(std::string_view sv) {
    while (!sv.empty() &&
           (sv.back() == '\n' || sv.back() == '\r' || sv.back() == ' ' || sv.back() == '\t')) {
        sv.remove_suffix(1);
    }
    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t')) {
        sv.remove_prefix(1);
    }
    return std::string(sv);
}

[[nodiscard]] bool has_ascii_control_char(std::string_view sv) noexcept {
    for (const char ch : sv) {
        const auto byte = static_cast<unsigned char>(ch);
        if (byte < 0x20u || byte == 0x7fu) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] bool has_ascii_whitespace_or_control(std::string_view sv) noexcept {
    for (const char ch : sv) {
        const auto byte = static_cast<unsigned char>(ch);
        if (byte <= 0x20u || byte == 0x7fu) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] std::expected<void, std::string> validate_git_url(std::string_view name,
                                                                std::string_view url) {
    if (url.empty()) {
        return std::unexpected(std::format("git dependency '{}' has an empty URL", name));
    }
    if (url.starts_with('-')) {
        return std::unexpected(std::format(
            "git dependency '{}' has invalid URL '{}': cannot start with '-'", name, url));
    }
    if (has_ascii_control_char(url)) {
        return std::unexpected(std::format(
            "git dependency '{}' has invalid URL: contains ASCII control characters", name));
    }
    return {};
}

[[nodiscard]] std::expected<void, std::string>
validate_git_ref(std::string_view name, std::string_view kind, std::string_view ref,
                 bool is_named_ref) {
    if (ref.empty()) {
        return {};
    }
    if (ref.starts_with('-')) {
        return std::unexpected(std::format(
            "git dependency '{}' has invalid {} '{}': cannot start with '-'", name, kind, ref));
    }
    if (has_ascii_whitespace_or_control(ref)) {
        return std::unexpected(std::format(
            "git dependency '{}' has invalid {}: contains whitespace or ASCII control characters",
            name, kind));
    }
    if (is_named_ref && (ref.contains("..") || ref.contains("@{"))) {
        return std::unexpected(std::format(
            "git dependency '{}' has invalid {} '{}': cannot contain '..' or '@{{'", name, kind,
            ref));
    }
    return {};
}

[[nodiscard]] bool is_hex_sha40(std::string_view s) noexcept {
    if (s.size() != 40) {
        return false;
    }
    for (const char ch : s) {
        const bool ok =
            (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F');
        if (!ok) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] std::filesystem::path unique_sibling_tmp(const std::filesystem::path& base,
                                                       std::string_view tag) {
    static std::atomic<std::uint64_t> counter{0};
    const auto id = counter.fetch_add(1, std::memory_order_relaxed);
    const auto tid = std::hash<std::thread::id>{}(std::this_thread::get_id());
    auto p = base;
    p += std::format(".{}-{}-{:x}", tag, id, tid);
    return p;
}

[[nodiscard]] std::string first_non_empty(const std::string& primary, const std::string& fallback) {
    return primary.empty() ? fallback : primary;
}

[[nodiscard]] std::expected<argo::process::ProcessResult, std::string>
run_git(std::vector<std::string> args, std::optional<std::filesystem::path> working_dir,
        argo::process::ProcessRunner& runner,
        std::map<std::string, std::string> env_overrides = {}) {
    argo::process::CommandSpec cmd;
    cmd.args = std::move(args);
    cmd.working_dir = std::move(working_dir);
    cmd.capture_output = true;
    cmd.capture_stderr_separately = true;
    cmd.env_overrides = std::move(env_overrides);
    auto res = runner.run(cmd);
    if (!res) {
        return std::unexpected(std::format("failed to execute git: {}", res.error()));
    }
    if (res->exit_code != 0) {
        const std::string detail =
            trim_line_endings(first_non_empty(res->stderr_output, res->output));
        return std::unexpected(
            std::format("git exited with status {}: {}", res->exit_code, detail));
    }
    return *res;
}

[[nodiscard]] std::optional<std::string> try_resolve_local_sha(const std::filesystem::path& db_dir,
                                                               const std::string& ref,
                                                               argo::process::ProcessRunner& runner) {
    const auto rev_res =
        run_git({"git", "--git-dir", db_dir.string(), "rev-parse", "--verify", ref}, std::nullopt,
                runner);
    if (!rev_res) {
        return std::nullopt;
    }
    std::string sha =
        trim_line_endings(first_non_empty(rev_res->stdout_output, rev_res->output));
    for (char& ch : sha) {
        if (ch >= 'A' && ch <= 'F') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
    if (!is_hex_sha40(sha)) {
        return std::nullopt;
    }
    return sha;
}

[[nodiscard]] std::optional<std::string> read_env_var(const char* name) {
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4996)
#endif
    const char* val = std::getenv(name);
#ifdef _MSC_VER
#pragma warning(pop)
#endif
    if (val == nullptr || val[0] == '\0') {
        return std::nullopt;
    }
    return std::string(val);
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
        std::error_code ex_ec;
        if (std::filesystem::exists(to, ex_ec) && !ex_ec) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(delay_ms));
        ec.clear();
        std::filesystem::rename(from, to, ec);
    }
#endif
}

void log_fetching_status(std::string_view name, const GitSpec& spec) {
    if (const auto quiet = read_env_var("ARGO_QUIET");
        quiet.has_value() && (*quiet == "1" || *quiet == "true")) {
        return;
    }
    std::string ref_desc;
    if (!spec.tag.empty()) {
        ref_desc = std::format(" (tag {})", spec.tag);
    } else if (!spec.branch.empty()) {
        ref_desc = std::format(" (branch {})", spec.branch);
    } else if (!spec.rev.empty()) {
        const auto short_r = spec.rev.size() > 12 ? spec.rev.substr(0, 12) : spec.rev;
        ref_desc = std::format(" (rev {})", short_r);
    }
    std::println(std::cerr, "    Fetching {} from {}{}", name, spec.url, ref_desc);
}

// Fetches the requested ref into the bare repository `target_db` using shallow `--depth=1`
// whenever possible, falling back to `--filter=blob:none` / full fetch for unadvertised SHAs.
[[nodiscard]] std::expected<void, std::string>
fetch_ref_into_db(const std::filesystem::path& target_db, std::string_view name,
                  const GitSpec& spec, argo::process::ProcessRunner& runner) {
    log_fetching_status(name, spec);

    if (!spec.tag.empty()) {
        const std::string refspec =
            std::format("+refs/tags/{}:refs/tags/{}", spec.tag, spec.tag);
        auto r = run_git({"git", "--git-dir", target_db.string(), "fetch", "--depth=1",
                          "--no-tags", "--", spec.url, refspec},
                         std::nullopt, runner);
        if (!r) {
            return std::unexpected(std::format("failed to fetch tag '{}' for '{}' from '{}': {}",
                                               spec.tag, name, spec.url, r.error()));
        }
        return {};
    }

    if (!spec.branch.empty()) {
        const std::string refspec =
            std::format("+refs/heads/{}:refs/heads/{}", spec.branch, spec.branch);
        auto r = run_git({"git", "--git-dir", target_db.string(), "fetch", "--depth=1",
                          "--no-tags", "--", spec.url, refspec},
                         std::nullopt, runner);
        if (!r) {
            return std::unexpected(
                std::format("failed to fetch branch '{}' for '{}' from '{}': {}", spec.branch, name,
                            spec.url, r.error()));
        }
        return {};
    }

    if (!spec.rev.empty()) {
        // Fast path: direct shallow SHA fetch (supported by GitHub, GitLab, Gitea, Git 2.20+).
        if (auto shallow = run_git({"git", "--git-dir", target_db.string(), "fetch", "--depth=1",
                                    "--no-tags", "--", spec.url, spec.rev},
                                   std::nullopt, runner);
            shallow) {
            return {};
        }
        // Fallback 1: blobless partial fetch of refs (avoids downloading historical blobs).
        if (auto partial =
                run_git({"git", "--git-dir", target_db.string(), "fetch", "--filter=blob:none",
                         "--tags", "--", spec.url, "+refs/heads/*:refs/heads/*"},
                        std::nullopt, runner);
            partial) {
            return {};
        }
        // Fallback 2: full fetch for legacy/local servers that don't support `--filter=blob:none`.
        auto full = run_git({"git", "--git-dir", target_db.string(), "fetch", "--tags", "--",
                             spec.url, "+refs/heads/*:refs/heads/*"},
                            std::nullopt, runner);
        if (!full) {
            return std::unexpected(std::format("failed to fetch rev '{}' for '{}' from '{}': {}",
                                               spec.rev, name, spec.url, full.error()));
        }
        return {};
    }

    // Default HEAD fetch (shallow depth=1).
    auto r = run_git({"git", "--git-dir", target_db.string(), "fetch", "--depth=1", "--no-tags",
                      "--", spec.url, "+HEAD:refs/argo/head"},
                     std::nullopt, runner);
    if (!r) {
        return std::unexpected(std::format("failed to fetch HEAD for '{}' from '{}': {}", name,
                                           spec.url, r.error()));
    }
    return {};
}

} // namespace

std::filesystem::path resolve_cache_root(const std::filesystem::path& override_root) {
    if (!override_root.empty()) {
        return override_root;
    }
    if (const auto env_cache = read_env_var("ARGO_CACHE_DIR"); env_cache.has_value()) {
        return std::filesystem::path(*env_cache);
    }
#ifdef _WIN32
    if (const auto local_app_data = read_env_var("LOCALAPPDATA"); local_app_data.has_value()) {
        return std::filesystem::path(*local_app_data) / "argo" / "cache";
    }
    if (const auto user_profile = read_env_var("USERPROFILE"); user_profile.has_value()) {
        return std::filesystem::path(*user_profile) / ".argo" / "cache";
    }
#else
    if (const auto xdg = read_env_var("XDG_CACHE_HOME"); xdg.has_value()) {
        return std::filesystem::path(*xdg) / "argo";
    }
    if (const auto home = read_env_var("HOME"); home.has_value()) {
        return std::filesystem::path(*home) / ".cache" / "argo";
    }
#endif
    std::error_code ec;
    const auto tmp = std::filesystem::temp_directory_path(ec);
    if (!ec && !tmp.empty()) {
        return tmp / "argo-cache";
    }
    return std::filesystem::path(".argo-cache");
}

std::string sanitize_cache_name(std::string_view name) {
    std::string out;
    out.reserve(name.size());
    for (const char ch : name) {
        const bool safe = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                          (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' || ch == '.';
        out.push_back(safe ? ch : '_');
    }
    if (out.empty() || out == "." || out == "..") {
        return "pkg";
    }
    return out;
}

void cleanup_stale_git_temps(const std::filesystem::path& cache_root) {
    const auto root = resolve_cache_root(cache_root);
    for (const auto& sub : {root / "git" / "db", root / "git" / "checkouts"}) {
        std::error_code ec;
        if (!std::filesystem::is_directory(sub, ec) || ec) {
            continue;
        }
        for (const auto& entry : std::filesystem::directory_iterator(sub, ec)) {
            if (ec) {
                break;
            }
            const auto fname = entry.path().filename().string();
            if (fname.contains(".gitdb-tmp-") || fname.contains(".checkout-tmp-")) {
                std::error_code rm_ec;
                std::filesystem::remove_all(entry.path(), rm_ec);
            }
        }
    }
}

std::expected<GitCheckout, std::string>
fetch_git_dependency(std::string_view name, const GitSpec& spec,
                     const std::filesystem::path& cache_root, bool offline,
                     argo::process::ProcessRunner& runner) {
    if (name.empty()) {
        return std::unexpected("git dependency name cannot be empty");
    }
    if (auto v = validate_git_url(name, spec.url); !v) {
        return std::unexpected(std::move(v.error()));
    }
    if (auto v = validate_git_ref(name, "tag", spec.tag, /*is_named_ref=*/true); !v) {
        return std::unexpected(std::move(v.error()));
    }
    if (auto v = validate_git_ref(name, "branch", spec.branch, /*is_named_ref=*/true); !v) {
        return std::unexpected(std::move(v.error()));
    }
    if (auto v = validate_git_ref(name, "rev", spec.rev, /*is_named_ref=*/false); !v) {
        return std::unexpected(std::move(v.error()));
    }

    const int ref_kinds = static_cast<int>(!spec.tag.empty()) +
                          static_cast<int>(!spec.branch.empty()) +
                          static_cast<int>(!spec.rev.empty());
    if (ref_kinds > 1) {
        return std::unexpected(std::format(
            "git dependency '{}' must specify at most one of tag, branch, or rev", name));
    }

    const std::string url_hash = argo::sha256::sha256_hex(spec.url).substr(0, 16);
    const std::string cache_key = std::format("{}-{}", sanitize_cache_name(name), url_hash);

    const std::filesystem::path db_dir = cache_root / "git" / "db" / cache_key;
    const std::filesystem::path checkouts_parent = cache_root / "git" / "checkouts" / cache_key;

    std::string target_ref = "refs/argo/head^{commit}";
    if (!spec.rev.empty()) {
        target_ref = std::format("{}^{{commit}}", spec.rev);
    } else if (!spec.tag.empty()) {
        target_ref = std::format("refs/tags/{}^{{commit}}", spec.tag);
    } else if (!spec.branch.empty()) {
        target_ref = std::format("refs/heads/{}^{{commit}}", spec.branch);
    }

    // Fast path: if an exact 40-char rev checkout is already materialized on disk, skip git!
    if (!spec.rev.empty() && is_hex_sha40(spec.rev)) {
        std::string lower_rev = spec.rev;
        for (char& ch : lower_rev) {
            if (ch >= 'A' && ch <= 'F') {
                ch = static_cast<char>(ch - 'A' + 'a');
            }
        }
        const auto fast_dir = checkouts_parent / lower_rev.substr(0, 12);
        if (const auto ex = argo::fs::is_directory(fast_dir); ex && *ex) {
            return GitCheckout{fast_dir, std::move(lower_rev)};
        }
    }

    // Step 1: Ensure bare cache repo exists and contains the requested ref.
    const auto db_exists = argo::fs::is_directory(db_dir);
    if (!db_exists) {
        return std::unexpected(db_exists.error());
    }

    if (!*db_exists) {
        if (offline) {
            return std::unexpected(std::format(
                "cannot clone git dependency '{}' from '{}' in offline mode (no cached repo at "
                "'{}')",
                name, spec.url, db_dir.string()));
        }
        if (auto mk = argo::fs::create_directories(db_dir.parent_path()); !mk) {
            return std::unexpected(mk.error());
        }
        const auto tmp_db = unique_sibling_tmp(db_dir, "gitdb-tmp");
        auto init_res = run_git({"git", "init", "--bare", "-q", tmp_db.string()}, std::nullopt,
                                runner);
        if (!init_res) {
            std::error_code rm_ec;
            std::filesystem::remove_all(tmp_db, rm_ec);
            return std::unexpected(
                std::format("failed to initialize git cache for '{}': {}", name, init_res.error()));
        }
        if (auto fetch_res = fetch_ref_into_db(tmp_db, name, spec, runner); !fetch_res) {
            std::error_code rm_ec;
            std::filesystem::remove_all(tmp_db, rm_ec);
            return std::unexpected(fetch_res.error());
        }

        std::error_code exists_ec;
        if (std::filesystem::exists(tmp_db, exists_ec) && !exists_ec) {
            std::error_code ren_ec;
            rename_with_retry(tmp_db, db_dir, ren_ec);
            if (ren_ec) {
                std::error_code rm_ec;
                std::filesystem::remove_all(tmp_db, rm_ec);
                const auto now_exists = argo::fs::is_directory(db_dir);
                if (!now_exists || !*now_exists) {
                    return std::unexpected(std::format("failed to commit git cache '{}': {}",
                                                       db_dir.string(), ren_ec.message()));
                }
            }
        }
    } else if (!offline) {
        // Immutable refs (tags and pinned revs) already present in `db_dir` need ZERO network!
        const bool is_immutable = !spec.tag.empty() || !spec.rev.empty();
        const bool already_cached =
            is_immutable && try_resolve_local_sha(db_dir, target_ref, runner).has_value();
        if (!already_cached) {
            if (auto fetch_res = fetch_ref_into_db(db_dir, name, spec, runner); !fetch_res) {
                return std::unexpected(fetch_res.error());
            }
        }
    }

    // Step 2: Resolve exact 40-char commit SHA (checking legacy `HEAD` if `refs/argo/head` absent).
    auto rev_res =
        run_git({"git", "--git-dir", db_dir.string(), "rev-parse", "--verify", target_ref},
                std::nullopt, runner);
    if (!rev_res && spec.tag.empty() && spec.branch.empty() && spec.rev.empty()) {
        rev_res = run_git({"git", "--git-dir", db_dir.string(), "rev-parse", "--verify",
                           "HEAD^{commit}"},
                          std::nullopt, runner);
    }
    if (!rev_res) {
        return std::unexpected(std::format("failed to resolve ref '{}' for git dependency '{}': {}",
                                           target_ref, name, rev_res.error()));
    }

    std::string resolved_rev =
        trim_line_endings(first_non_empty(rev_res->stdout_output, rev_res->output));
    for (char& ch : resolved_rev) {
        if (ch >= 'A' && ch <= 'F') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
    if (!is_hex_sha40(resolved_rev)) {
        return std::unexpected(
            std::format("git rev-parse returned invalid commit SHA '{}' for '{}' ({})",
                        resolved_rev, name, target_ref));
    }

    // Step 3: Materialize clean working tree at `checkouts/<cache_key>/<short_rev>`.
    const std::string short_rev = resolved_rev.substr(0, 12);
    const std::filesystem::path checkout_dir = checkouts_parent / short_rev;

    const auto checkout_exists = argo::fs::is_directory(checkout_dir);
    if (!checkout_exists) {
        return std::unexpected(checkout_exists.error());
    }
    if (*checkout_exists) {
        return GitCheckout{checkout_dir, resolved_rev};
    }

    if (auto mk = argo::fs::create_directories(checkouts_parent); !mk) {
        return std::unexpected(mk.error());
    }

    const auto tmp_checkout = unique_sibling_tmp(checkout_dir, "checkout-tmp");
    if (auto mk = argo::fs::create_directories(tmp_checkout); !mk) {
        return std::unexpected(mk.error());
    }
    const auto tmp_index = unique_sibling_tmp(checkout_dir, "checkout-idx");

    auto materialize = run_git(
        {"git", "--git-dir", db_dir.string(), "--work-tree", tmp_checkout.string(), "checkout",
         "--force", resolved_rev, "--", "."},
        std::nullopt, runner, {{"GIT_INDEX_FILE", tmp_index.string()}});
    {
        std::error_code idx_ec;
        std::filesystem::remove(tmp_index, idx_ec);
    }
    if (!materialize) {
        std::error_code rm_ec;
        std::filesystem::remove_all(tmp_checkout, rm_ec);
        return std::unexpected(std::format("failed to materialize checkout for '{}' ({}): {}", name,
                                           short_rev, materialize.error()));
    }

    std::error_code exists_ec;
    if (std::filesystem::exists(tmp_checkout, exists_ec) && !exists_ec) {
        std::error_code ren_ec;
        rename_with_retry(tmp_checkout, checkout_dir, ren_ec);
        if (ren_ec) {
            std::error_code rm_ec;
            std::filesystem::remove_all(tmp_checkout, rm_ec);
            const auto now_exists = argo::fs::is_directory(checkout_dir);
            if (!now_exists || !*now_exists) {
                return std::unexpected(std::format("failed to commit git checkout '{}': {}",
                                                   checkout_dir.string(), ren_ec.message()));
            }
        }
    }

    return GitCheckout{checkout_dir, resolved_rev};
}

} // namespace argo::git_source
