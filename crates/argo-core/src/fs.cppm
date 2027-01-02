module;

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/file.h>
#include <unistd.h>

export module argo.fs;

import std;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.fs`)
// Thin std::expected wrappers over std::filesystem & file I/O so callers
// never have to repeat `std::error_code ec;` boilerplate.
// ---------------------------------------------------------------------------

export namespace argo::fs {

// Checks whether `path` exists on disk.
// Returns `false` if missing; returns `std::unexpected` on OS/permission errors.
[[nodiscard]] std::expected<bool, std::string> exists(const std::filesystem::path& path);

// Checks whether `path` exists and is a directory.
// Returns `false` if missing or not a directory; returns `std::unexpected` on OS errors.
[[nodiscard]] std::expected<bool, std::string> is_directory(const std::filesystem::path& path);

// Creates `path` and any missing parent directories (like `mkdir -p`).
// Succeeds (returns `{}`) if the directory already exists.
[[nodiscard]] std::expected<void, std::string>
create_directories(const std::filesystem::path& path);

// Recursively removes `path` and all its contents (like `rm -rf`).
// Succeeds (returns `{}`) if `path` does not exist.
[[nodiscard]] std::expected<void, std::string> remove_all(const std::filesystem::path& path);

// Lightweight file metadata (modification time in nanoseconds + byte size) used
// by persistent metadata caches.
struct FileMeta {
    std::int64_t mtime_ns = 0;
    std::uintmax_t size = 0;
};

// Returns the last modification timestamp of `path`, or `std::nullopt` if `path`
// does not exist or cannot be inspected.
[[nodiscard]] std::optional<std::filesystem::file_time_type>
last_write_time(const std::filesystem::path& path) noexcept;

// Returns `(mtime_ns, byte_size)` for regular file `path`, or `std::nullopt` on error.
[[nodiscard]] std::optional<FileMeta> file_meta(const std::filesystem::path& path) noexcept;

// Returns true iff `output` exists and is at least as new as every file in `inputs`.
// Conservatively returns `false` if `output` or any input is missing.
[[nodiscard]] bool is_up_to_date(const std::filesystem::path& output,
                                 std::span<const std::filesystem::path> inputs) noexcept;

// Recursively discovers regular files under `root` whose extension matches one of
// `extensions` (e.g. {".cppm", ".cpp"}), sorted deterministically by path.
// Returns an empty vector if `root` does not exist.
[[nodiscard]] std::expected<std::vector<std::filesystem::path>, std::string>
list_files_recursive(const std::filesystem::path& root,
                     std::span<const std::string_view> extensions);

// Reads the entire contents of `path` in binary mode (preserving exact bytes/newlines).
// Fails if `path` does not exist, is a directory, or cannot be read.
[[nodiscard]] std::expected<std::string, std::string>
read_text_file(const std::filesystem::path& path);

// Writes `content` to `path` in binary mode, creating or truncating the file.
// Fails if the parent directory does not exist or writing fails.
[[nodiscard]] std::expected<void, std::string> write_text_file(const std::filesystem::path& path,
                                                               std::string_view content);

// Writes `content` atomically to `path` via a unique sibling temp file + `rename`.
[[nodiscard]] std::expected<void, std::string>
write_text_file_atomic(const std::filesystem::path& path, std::string_view content);

// Commits `tmp_path` to `dst_path` ONLY if `dst_path` is missing or differs in
// content bytes (Early-Cutoff restat). If byte-identical, deletes `tmp_path` and
// preserves `dst_path`'s existing mtime, returning `false`. If `tmp_path` is
// absent (e.g. mocked process runner), conservatively returns `true`.
[[nodiscard]] std::expected<bool, std::string>
commit_file_if_changed(const std::filesystem::path& tmp_path,
                       const std::filesystem::path& dst_path);

// Atomically installs an executable file `src` to `dst` (creates parent dirs,
// copies to a sibling temp file, sets 0755 permissions, and renames over `dst`
// to avoid ETXTBSY when upgrading a running binary in-place).
[[nodiscard]] std::expected<void, std::string> install_executable(const std::filesystem::path& src,
                                                                  const std::filesystem::path& dst);

// Move-only RAII guard holding an exclusive advisory POSIX `flock` on
// `<target_dir>/.argo-lock`. Same-thread nested acquisitions within the same
// process are reentrant (reference-counted) so nested build/test entrypoints
// never self-deadlock, while concurrent processes serialize safely.
class TargetDirLock {
  public:
    TargetDirLock() noexcept = default;
    TargetDirLock(const TargetDirLock&) = delete;
    TargetDirLock& operator=(const TargetDirLock&) = delete;

    TargetDirLock(TargetDirLock&& other) noexcept : key_(std::move(other.key_)) {
        other.key_.clear();
    }

    TargetDirLock& operator=(TargetDirLock&& other) noexcept {
        if (this != &other) {
            unlock();
            key_ = std::move(other.key_);
            other.key_.clear();
        }
        return *this;
    }

    ~TargetDirLock() {
        unlock();
    }

    [[nodiscard]] bool is_locked() const noexcept {
        return !key_.empty();
    }

    void unlock() noexcept;

  private:
    explicit TargetDirLock(std::string key) noexcept : key_(std::move(key)) {}

    friend std::expected<TargetDirLock, std::string>
    acquire_target_lock(const std::filesystem::path& target_dir);

    std::string key_ = {};
};

// Creates `target_dir` if needed, opens `<target_dir>/.argo-lock`, and acquires
// an exclusive advisory `flock` (reentrant on the same thread in-process).
[[nodiscard]] std::expected<TargetDirLock, std::string>
acquire_target_lock(const std::filesystem::path& target_dir);

} // namespace argo::fs

// ---------------------------------------------------------------------------
// Public API implementations
// ---------------------------------------------------------------------------

namespace argo::fs {

std::expected<bool, std::string> exists(const std::filesystem::path& path) {
    std::error_code ec;
    const bool ok = std::filesystem::exists(path, ec);
    if (ec) {
        return std::unexpected(
            std::format("failed to inspect '{}': {}", path.string(), ec.message()));
    }
    return ok;
}

std::expected<bool, std::string> is_directory(const std::filesystem::path& path) {
    std::error_code ec;
    const bool ok = std::filesystem::is_directory(path, ec);
    if (ec) {
        if (ec == std::errc::no_such_file_or_directory || ec == std::errc::not_a_directory) {
            return false;
        }
        return std::unexpected(
            std::format("failed to inspect '{}': {}", path.string(), ec.message()));
    }
    return ok;
}

std::expected<void, std::string> create_directories(const std::filesystem::path& path) {
    std::error_code ec;
    std::filesystem::create_directories(path, ec);
    if (ec) {
        return std::unexpected(
            std::format("failed to create '{}': {}", path.string(), ec.message()));
    }
    return {};
}

std::expected<void, std::string> remove_all(const std::filesystem::path& path) {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
    if (ec) {
        return std::unexpected(
            std::format("failed to remove '{}': {}", path.string(), ec.message()));
    }
    return {};
}

std::optional<std::filesystem::file_time_type>
last_write_time(const std::filesystem::path& path) noexcept {
    std::error_code ec;
    const auto mtime = std::filesystem::last_write_time(path, ec);
    if (ec) {
        return std::nullopt;
    }
    return mtime;
}

std::optional<FileMeta> file_meta(const std::filesystem::path& path) noexcept {
    std::error_code ec;
    const auto mtime = std::filesystem::last_write_time(path, ec);
    if (ec) {
        return std::nullopt;
    }
    const auto sz = std::filesystem::file_size(path, ec);
    if (ec) {
        return std::nullopt;
    }
    const auto ns =
        std::chrono::duration_cast<std::chrono::nanoseconds>(mtime.time_since_epoch()).count();
    return FileMeta{static_cast<std::int64_t>(ns), sz};
}

bool is_up_to_date(const std::filesystem::path& output,
                   std::span<const std::filesystem::path> inputs) noexcept {
    const auto out_time = argo::fs::last_write_time(output);
    if (!out_time) {
        return false;
    }
    for (const auto& in : inputs) {
        const auto in_time = argo::fs::last_write_time(in);
        if (!in_time || *out_time < *in_time) {
            return false;
        }
    }
    return true;
}

std::expected<std::vector<std::filesystem::path>, std::string>
list_files_recursive(const std::filesystem::path& root,
                     std::span<const std::string_view> extensions) {
    const auto is_dir = argo::fs::is_directory(root);
    if (!is_dir) {
        return std::unexpected(is_dir.error());
    }
    if (!*is_dir) {
        return std::vector<std::filesystem::path>{};
    }

    std::vector<std::filesystem::path> files;
    std::error_code ec;
    for (std::filesystem::recursive_directory_iterator it(root, ec), end; it != end && !ec;
         it.increment(ec)) {
        std::error_code entry_ec;
        if (!it->is_regular_file(entry_ec) || entry_ec) {
            continue;
        }
        const auto ext = it->path().extension().string();
        if (std::ranges::find(extensions, ext) != extensions.end()) {
            files.push_back(it->path());
        }
    }
    if (ec) {
        return std::unexpected(
            std::format("failed to scan directory '{}': {}", root.string(), ec.message()));
    }
    std::ranges::sort(files);
    return files;
}

std::expected<std::string, std::string> read_text_file(const std::filesystem::path& path) {
    const auto dir_check = argo::fs::is_directory(path);
    if (!dir_check) {
        return std::unexpected(dir_check.error());
    }
    if (*dir_check) {
        return std::unexpected(std::format("'{}' is a directory", path.string()));
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return std::unexpected(std::format("failed to open '{}'", path.string()));
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    if (in.bad()) {
        return std::unexpected(std::format("failed to read '{}'", path.string()));
    }
    return ss.str();
}

std::expected<void, std::string> write_text_file(const std::filesystem::path& path,
                                                 std::string_view content) {
    std::ofstream out(path, std::ios::binary);
    if (!out) {
        return std::unexpected(std::format("failed to open '{}'", path.string()));
    }
    out << content;
    if (!out) {
        return std::unexpected(std::format("failed to write '{}'", path.string()));
    }
    return {};
}

std::expected<void, std::string> write_text_file_atomic(const std::filesystem::path& path,
                                                        std::string_view content) {
    static std::atomic<std::uint64_t> seq{0};
    const auto id = seq.fetch_add(1, std::memory_order_relaxed);
    const auto tid_hash = std::hash<std::thread::id>{}(std::this_thread::get_id());
    auto tmp_path = path;
    tmp_path += std::format(".argo-tmp-{}-{:x}", id, tid_hash);

    if (auto w = argo::fs::write_text_file(tmp_path, content); !w) {
        return std::unexpected(w.error());
    }
    std::error_code ec;
    std::filesystem::rename(tmp_path, path, ec);
    if (ec) {
        std::error_code rm_ec;
        std::filesystem::remove(tmp_path, rm_ec);
        return std::unexpected(
            std::format("failed to commit '{}': {}", path.string(), ec.message()));
    }
    return {};
}

[[nodiscard]] bool files_have_identical_bytes(const std::filesystem::path& a,
                                              const std::filesystem::path& b) noexcept {
    std::error_code ec;
    const auto sz_a = std::filesystem::file_size(a, ec);
    if (ec) {
        return false;
    }
    const auto sz_b = std::filesystem::file_size(b, ec);
    if (ec || sz_a != sz_b) {
        return false;
    }

    std::ifstream fa(a, std::ios::binary);
    std::ifstream fb(b, std::ios::binary);
    if (!fa || !fb) {
        return false;
    }

    constexpr std::size_t kBufSize = 65536;
    std::array<char, kBufSize> buf_a{};
    std::array<char, kBufSize> buf_b{};
    while (fa && fb) {
        fa.read(buf_a.data(), static_cast<std::streamsize>(buf_a.size()));
        fb.read(buf_b.data(), static_cast<std::streamsize>(buf_b.size()));
        const auto na = fa.gcount();
        const auto nb = fb.gcount();
        if (na != nb) {
            return false;
        }
        if (na == 0) {
            break;
        }
        if (std::memcmp(buf_a.data(), buf_b.data(), static_cast<std::size_t>(na)) != 0) {
            return false;
        }
    }
    return !fa.bad() && !fb.bad();
}

std::expected<bool, std::string> commit_file_if_changed(const std::filesystem::path& tmp_path,
                                                        const std::filesystem::path& dst_path) {
    std::error_code ec;
    if (!std::filesystem::exists(tmp_path, ec) || ec) {
        // Mocked runners do not produce files on disk; conservatively report changed.
        return true;
    }
    if (std::filesystem::exists(dst_path, ec) && !ec &&
        files_have_identical_bytes(tmp_path, dst_path)) {
        std::filesystem::remove(tmp_path, ec);
        return false;
    }
    std::filesystem::rename(tmp_path, dst_path, ec);
    if (ec) {
        std::error_code rm_ec;
        std::filesystem::remove(tmp_path, rm_ec);
        return std::unexpected(
            std::format("failed to commit '{}': {}", dst_path.string(), ec.message()));
    }
    return true;
}

std::expected<void, std::string> install_executable(const std::filesystem::path& src,
                                                    const std::filesystem::path& dst) {
    if (const auto parent = dst.parent_path(); !parent.empty()) {
        if (auto r = argo::fs::create_directories(parent); !r) {
            return std::unexpected(r.error());
        }
    }

    auto tmp_dst = dst;
    tmp_dst += ".argo-install.tmp";
    std::error_code ec;
    std::filesystem::copy_file(src, tmp_dst, std::filesystem::copy_options::overwrite_existing, ec);
    if (ec) {
        return std::unexpected(std::format("failed to copy '{}' to '{}': {}", src.string(),
                                           dst.string(), ec.message()));
    }

    constexpr auto kExecPerms =
        std::filesystem::perms::owner_all | std::filesystem::perms::group_read |
        std::filesystem::perms::group_exec | std::filesystem::perms::others_read |
        std::filesystem::perms::others_exec;
    std::filesystem::permissions(tmp_dst, kExecPerms, std::filesystem::perm_options::replace, ec);
    if (ec) {
        std::filesystem::remove(tmp_dst, ec);
        return std::unexpected(std::format("failed to set executable permissions on '{}': {}",
                                           dst.string(), ec.message()));
    }

    std::filesystem::rename(tmp_dst, dst, ec);
    if (ec) {
        std::error_code rm_ec;
        std::filesystem::remove(tmp_dst, rm_ec);
        return std::unexpected(
            std::format("failed to install '{}': {}", dst.string(), ec.message()));
    }
    return {};
}

namespace {

struct TargetLockEntry {
    int fd = -1;
    std::thread::id owner = {};
    std::size_t refcount = 0;
};

struct TargetLockRegistry {
    std::mutex mtx;
    std::condition_variable cv;
    std::map<std::string, TargetLockEntry, std::less<>> entries;
};

[[nodiscard]] TargetLockRegistry& target_lock_registry() {
    static TargetLockRegistry reg;
    return reg;
}

} // namespace

void TargetDirLock::unlock() noexcept {
    if (key_.empty()) {
        return;
    }
    int fd_to_close = -1;
    auto& reg = target_lock_registry();
    {
        std::scoped_lock lock(reg.mtx);
        if (const auto it = reg.entries.find(key_); it != reg.entries.end()) {
            if (it->second.refcount > 1) {
                --it->second.refcount;
            } else {
                fd_to_close = it->second.fd;
                reg.entries.erase(it);
                reg.cv.notify_all();
            }
        }
    }
    if (fd_to_close >= 0) {
        (void)::flock(fd_to_close, LOCK_UN);
        (void)::close(fd_to_close);
    }
    key_.clear();
}

std::expected<TargetDirLock, std::string>
acquire_target_lock(const std::filesystem::path& target_dir) {
    if (auto mk = argo::fs::create_directories(target_dir); !mk) {
        return std::unexpected(mk.error());
    }

    std::error_code ec;
    auto canon_dir = std::filesystem::weakly_canonical(target_dir, ec);
    if (ec) {
        canon_dir = target_dir.lexically_normal();
    }
    const auto lock_path = canon_dir / ".argo-lock";
    const std::string key = lock_path.string();
    const auto self_tid = std::this_thread::get_id();

    auto& reg = target_lock_registry();
    {
        std::unique_lock lock(reg.mtx);
        reg.cv.wait(lock, [&]() {
            const auto it = reg.entries.find(key);
            return it == reg.entries.end() || it->second.owner == self_tid;
        });
        if (const auto it = reg.entries.find(key); it != reg.entries.end()) {
            ++it->second.refcount;
            return TargetDirLock(key);
        }
        reg.entries.emplace(key, TargetLockEntry{.fd = -1, .owner = self_tid, .refcount = 1});
    }

    auto rollback_entry = [&]() {
        std::scoped_lock lock(reg.mtx);
        reg.entries.erase(key);
        reg.cv.notify_all();
    };

    const int fd = ::open(lock_path.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0666);
    if (fd < 0) {
        const int err = errno;
        rollback_entry();
        return std::unexpected(std::format("failed to open target lockfile '{}': {}",
                                           lock_path.string(), ::strerror(err)));
    }

    int rc = 0;
    do {
        rc = ::flock(fd, LOCK_EX | LOCK_NB);
    } while (rc != 0 && errno == EINTR);

    if (rc != 0 && (errno == EWOULDBLOCK || errno == EAGAIN)) {
        do {
            rc = ::flock(fd, LOCK_EX);
        } while (rc != 0 && errno == EINTR);
    }

    if (rc != 0) {
        const int err = errno;
        (void)::close(fd);
        rollback_entry();
        return std::unexpected(std::format("failed to lock target lockfile '{}': {}",
                                           lock_path.string(), ::strerror(err)));
    }

    {
        std::scoped_lock lock(reg.mtx);
        reg.entries.at(key).fd = fd;
    }
    return TargetDirLock(key);
}

} // namespace argo::fs
