module;

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <string.h>
#if defined(__linux__) && !defined(ARGO_FORCE_POLL_WATCH)
#include <sys/inotify.h>
#endif
#include <unistd.h>

export module argo.watch;

import std;
import argo.fs;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.watch`)
// Recursive Linux `inotify` + `poll()` debounced file watcher.
// - Skips `.git`, `target`, `build`, `.argo`, `.cache`, editor/temp files
//   (`*.tmp.*`, `*.swp`, `*.swo`, `*~`, `.#*`, `*.argo-tmp-*`), and optional
//   user glob patterns before registering watch descriptors.
// - Auto-watches newly created subdirectories and synthesizes events for any
//   files already created inside them to close the `mkdir -> open` race window.
// - Zero-CPU idle blocking via `poll()` with an async-signal/thread-safe
//   self-pipe wakeup mechanism.
// ---------------------------------------------------------------------------

export namespace argo::watch {

struct WatchOptions {
    // Coalescing quiet window after the last observed filesystem event.
    std::uint32_t debounce_ms = 150;
    // Optional cap on distinct paths collected in a single batch (0 = unlimited).
    std::size_t max_events = 0;
    // Maximum time to wait while idle before returning an empty batch (-1 = wait forever).
    int timeout_ms = -1;
    // Additional glob patterns (`*` and `?`) matched against filenames and relative paths.
    std::vector<std::string> extra_ignores = {};
    // When true, prunes default VCS/build/cache directories and editor temp files.
    bool respect_default_ignores = true;
};

// Matches `text` against a simple glob pattern supporting `*` and `?`.
[[nodiscard]] bool glob_match(std::string_view pattern, std::string_view text) noexcept;

// Returns true if `path` should be ignored under `opts`.
[[nodiscard]] bool is_ignored_path(const std::filesystem::path& path,
                                   const WatchOptions& opts = {}) noexcept;

// Abstract file-watcher interface for deterministic unit testing.
class FileWatcher {
  public:
    virtual ~FileWatcher() = default;

    // Blocks until a debounced batch of changed paths is ready, the idle timeout
    // expires (returning an empty vector), or `request_stop()` is called.
    [[nodiscard]] virtual std::expected<std::vector<std::filesystem::path>, std::string>
    wait_for_batch() = 0;

    // Wakes any blocked `wait_for_batch()` call cleanly.
    virtual void request_stop() noexcept = 0;
};

// Recursive Linux `inotify` watcher backed by `poll()` and a self-pipe.
class NativeFileWatcher final : public FileWatcher {
  public:
    [[nodiscard]] static std::expected<NativeFileWatcher, std::string>
    create(std::span<const std::filesystem::path> roots, WatchOptions opts = {});

    ~NativeFileWatcher() noexcept override;

    NativeFileWatcher(const NativeFileWatcher&) = delete;
    NativeFileWatcher& operator=(const NativeFileWatcher&) = delete;

    NativeFileWatcher(NativeFileWatcher&& other) noexcept;
    NativeFileWatcher& operator=(NativeFileWatcher&& other) noexcept;

    [[nodiscard]] std::expected<std::vector<std::filesystem::path>, std::string>
    wait_for_batch() override;

    void request_stop() noexcept override;

    [[nodiscard]] std::size_t watched_dir_count() const noexcept;

  private:
    NativeFileWatcher(int inotify_fd, int wake_read_fd, int wake_write_fd,
                      std::vector<std::filesystem::path> roots, WatchOptions opts) noexcept;

    void close_fds() noexcept;
#if defined(__linux__) && !defined(ARGO_FORCE_POLL_WATCH)
    [[nodiscard]] std::expected<void, std::string>
    add_watch_tree(const std::filesystem::path& dir, bool emit_existing_files,
                   std::set<std::filesystem::path>& batch);
    void remove_watch_wd(int wd) noexcept;
    void rename_watched_subtree(const std::filesystem::path& old_prefix,
                                const std::filesystem::path& new_prefix);
    [[nodiscard]] std::expected<bool, std::string>
    drain_inotify_events(std::set<std::filesystem::path>& batch);
#else
    struct FileStamp {
        std::filesystem::file_time_type mtime{};
        std::uintmax_t size = 0;
        bool operator==(const FileStamp&) const = default;
    };
    [[nodiscard]] std::map<std::filesystem::path, FileStamp> scan_snapshot(std::size_t& dir_count) const;
#endif

    int inotify_fd_ = -1;
    int wake_read_fd_ = -1;
    int wake_write_fd_ = -1;
    std::vector<std::filesystem::path> roots_ = {};
    WatchOptions opts_ = {};
#if defined(__linux__) && !defined(ARGO_FORCE_POLL_WATCH)
    std::map<int, std::filesystem::path> wd_to_dir_ = {};
    std::map<std::filesystem::path, int> dir_to_wd_ = {};
    std::map<std::uint32_t, std::filesystem::path> pending_moves_ = {};
#else
    std::map<std::filesystem::path, FileStamp> snapshot_ = {};
    std::size_t watched_dirs_ = 0;
#endif
};

// Backward-compatible alias until upper crates migrate to `NativeFileWatcher`.
using InotifyWatcher = NativeFileWatcher;

// Deterministic scripted watcher for unit tests without kernel I/O.
class FakeFileWatcher final : public FileWatcher {
  public:
    explicit FakeFileWatcher(std::vector<std::vector<std::filesystem::path>> batches);

    [[nodiscard]] std::expected<std::vector<std::filesystem::path>, std::string>
    wait_for_batch() override;

    void request_stop() noexcept override;

  private:
    std::vector<std::vector<std::filesystem::path>> batches_;
    std::size_t next_idx_ = 0;
    bool stopped_ = false;
};

// Convenience one-shot helper: installs recursive `inotify` watches over `roots`
// and waits for a single debounced batch of changes (or returns an empty vector
// if `opts.timeout_ms` expires).
[[nodiscard]] std::expected<std::vector<std::filesystem::path>, std::string>
wait_for_changes(std::span<const std::filesystem::path> roots, const WatchOptions& opts = {});

} // namespace argo::watch

// ---------------------------------------------------------------------------
// Implementations
// ---------------------------------------------------------------------------

namespace argo::watch {

namespace {

#if defined(__linux__) && !defined(ARGO_FORCE_POLL_WATCH)
constexpr std::uint32_t kWatchMask = IN_CLOSE_WRITE | IN_MODIFY | IN_ATTRIB | IN_CREATE |
                                     IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO | IN_DELETE_SELF |
                                     IN_MOVE_SELF | IN_ONLYDIR;
#endif

[[nodiscard]] int create_nonblock_cloexec_pipe(int fds[2]) noexcept {
#if defined(__linux__) && !defined(ARGO_FORCE_POLL_WATCH)
    return ::pipe2(fds, O_NONBLOCK | O_CLOEXEC);
#else
    if (::pipe(fds) != 0) {
        return -1;
    }
    for (int i = 0; i < 2; ++i) {
        const int fl = ::fcntl(fds[i], F_GETFL, 0);
        if (fl < 0 || ::fcntl(fds[i], F_SETFL, fl | O_NONBLOCK) != 0 ||
            ::fcntl(fds[i], F_SETFD, FD_CLOEXEC) != 0) {
            const int saved = errno;
            ::close(fds[0]);
            ::close(fds[1]);
            fds[0] = -1;
            fds[1] = -1;
            errno = saved;
            return -1;
        }
    }
    return 0;
#endif
}

constexpr std::array<std::string_view, 5> kDefaultIgnoredDirs = {
    ".git", "target", "build", ".argo", ".cache",
};

[[nodiscard]] bool is_default_ignored_filename(std::string_view name) noexcept {
    if (name.empty()) {
        return false;
    }
    if (name.ends_with('~') || name.ends_with(".swp") || name.ends_with(".swo") ||
        name.ends_with(".swx") || name.starts_with(".#")) {
        return true;
    }
    if (name.find(".tmp.") != std::string_view::npos ||
        name.find(".argo-tmp-") != std::string_view::npos ||
        name.find(".argo-install.tmp") != std::string_view::npos) {
        return true;
    }
    return false;
}

void drain_pipe_fd(int fd) noexcept {
    if (fd < 0) {
        return;
    }
    std::array<char, 64> buf{};
    while (true) {
        const ssize_t n = ::read(fd, buf.data(), buf.size());
        if (n <= 0) {
            break;
        }
    }
}

#if defined(__linux__) && !defined(ARGO_FORCE_POLL_WATCH)
[[nodiscard]] bool path_has_prefix(const std::filesystem::path& path,
                                   const std::filesystem::path& prefix) {
    auto pit = prefix.begin();
    auto it = path.begin();
    for (; pit != prefix.end(); ++pit, ++it) {
        if (it == path.end() || *it != *pit) {
            return false;
        }
    }
    return true;
}
#endif

} // namespace

bool glob_match(std::string_view pattern, std::string_view text) noexcept {
    std::size_t p = 0;
    std::size_t t = 0;
    std::size_t star_p = std::string_view::npos;
    std::size_t star_t = 0;

    while (t < text.size()) {
        if (p < pattern.size() && (pattern[p] == '?' || pattern[p] == text[t])) {
            ++p;
            ++t;
        } else if (p < pattern.size() && pattern[p] == '*') {
            star_p = p++;
            star_t = t;
        } else if (star_p != std::string_view::npos) {
            p = star_p + 1;
            t = ++star_t;
        } else {
            return false;
        }
    }
    while (p < pattern.size() && pattern[p] == '*') {
        ++p;
    }
    return p == pattern.size();
}

bool is_ignored_path(const std::filesystem::path& path, const WatchOptions& opts) noexcept {
    if (opts.respect_default_ignores) {
        for (const auto& part : path) {
            const std::string comp = part.string();
            if (std::ranges::find(kDefaultIgnoredDirs, comp) != kDefaultIgnoredDirs.end()) {
                return true;
            }
        }
        const std::string fname = path.filename().string();
        if (is_default_ignored_filename(fname)) {
            return true;
        }
    }

    if (!opts.extra_ignores.empty()) {
        const std::string full = path.generic_string();
        const std::string fname = path.filename().string();
        for (const auto& pat : opts.extra_ignores) {
            if (glob_match(pat, fname) || glob_match(pat, full)) {
                return true;
            }
            for (const auto& part : path) {
                if (glob_match(pat, part.string())) {
                    return true;
                }
            }
        }
    }
    return false;
}

NativeFileWatcher::NativeFileWatcher(int inotify_fd, int wake_read_fd, int wake_write_fd,
                                     std::vector<std::filesystem::path> roots,
                                     WatchOptions opts) noexcept
    : inotify_fd_(inotify_fd), wake_read_fd_(wake_read_fd), wake_write_fd_(wake_write_fd),
      roots_(std::move(roots)), opts_(std::move(opts)) {}

NativeFileWatcher::~NativeFileWatcher() noexcept {
    close_fds();
}

NativeFileWatcher::NativeFileWatcher(NativeFileWatcher&& other) noexcept
    : inotify_fd_(std::exchange(other.inotify_fd_, -1)),
      wake_read_fd_(std::exchange(other.wake_read_fd_, -1)),
      wake_write_fd_(std::exchange(other.wake_write_fd_, -1)), roots_(std::move(other.roots_)),
      opts_(std::move(other.opts_)),
#if defined(__linux__) && !defined(ARGO_FORCE_POLL_WATCH)
      wd_to_dir_(std::move(other.wd_to_dir_)), dir_to_wd_(std::move(other.dir_to_wd_)),
      pending_moves_(std::move(other.pending_moves_))
#else
      snapshot_(std::move(other.snapshot_)),
      watched_dirs_(std::exchange(other.watched_dirs_, 0))
#endif
{
}

NativeFileWatcher& NativeFileWatcher::operator=(NativeFileWatcher&& other) noexcept {
    if (this != &other) {
        close_fds();
        inotify_fd_ = std::exchange(other.inotify_fd_, -1);
        wake_read_fd_ = std::exchange(other.wake_read_fd_, -1);
        wake_write_fd_ = std::exchange(other.wake_write_fd_, -1);
        roots_ = std::move(other.roots_);
        opts_ = std::move(other.opts_);
#if defined(__linux__) && !defined(ARGO_FORCE_POLL_WATCH)
        wd_to_dir_ = std::move(other.wd_to_dir_);
        dir_to_wd_ = std::move(other.dir_to_wd_);
        pending_moves_ = std::move(other.pending_moves_);
#else
        snapshot_ = std::move(other.snapshot_);
        watched_dirs_ = std::exchange(other.watched_dirs_, 0);
#endif
    }
    return *this;
}

void NativeFileWatcher::close_fds() noexcept {
    if (inotify_fd_ >= 0) {
        ::close(inotify_fd_);
        inotify_fd_ = -1;
    }
    if (wake_read_fd_ >= 0) {
        ::close(wake_read_fd_);
        wake_read_fd_ = -1;
    }
    if (wake_write_fd_ >= 0) {
        ::close(wake_write_fd_);
        wake_write_fd_ = -1;
    }
}

std::expected<NativeFileWatcher, std::string>
NativeFileWatcher::create(std::span<const std::filesystem::path> roots, WatchOptions opts) {
    if (roots.empty()) {
        return std::unexpected("watch requires at least one root path");
    }

    int inotify_fd = -1;
#if defined(__linux__) && !defined(ARGO_FORCE_POLL_WATCH)
    inotify_fd = ::inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (inotify_fd < 0) {
        return std::unexpected(std::format("inotify_init1 failed: {}", ::strerror(errno)));
    }
#endif

    int wake_fds[2]{-1, -1};
    if (create_nonblock_cloexec_pipe(wake_fds) != 0) {
        const int err = errno;
        if (inotify_fd >= 0) {
            ::close(inotify_fd);
        }
        return std::unexpected(std::format("pipe failed: {}", ::strerror(err)));
    }

    std::vector<std::filesystem::path> normalized_roots;
    normalized_roots.reserve(roots.size());
    for (const auto& root : roots) {
        std::error_code ec;
        auto norm = std::filesystem::weakly_canonical(root, ec);
        if (ec) {
            norm = root.lexically_normal();
        }
        const auto is_dir = argo::fs::is_directory(norm);
        if (!is_dir) {
            if (inotify_fd >= 0) {
                ::close(inotify_fd);
            }
            ::close(wake_fds[0]);
            ::close(wake_fds[1]);
            return std::unexpected(is_dir.error());
        }
        if (!*is_dir) {
            if (inotify_fd >= 0) {
                ::close(inotify_fd);
            }
            ::close(wake_fds[0]);
            ::close(wake_fds[1]);
            return std::unexpected(
                std::format("watch root '{}' is not an existing directory", root.string()));
        }
        normalized_roots.push_back(std::move(norm));
    }

    NativeFileWatcher watcher(inotify_fd, wake_fds[0], wake_fds[1], std::move(normalized_roots),
                              std::move(opts));
#if defined(__linux__) && !defined(ARGO_FORCE_POLL_WATCH)
    std::set<std::filesystem::path> dummy_batch;
    for (const auto& root : watcher.roots_) {
        if (auto res = watcher.add_watch_tree(root, /*emit_existing_files=*/false, dummy_batch);
            !res) {
            return std::unexpected(std::move(res.error()));
        }
    }
#else
    watcher.snapshot_ = watcher.scan_snapshot(watcher.watched_dirs_);
#endif
    return watcher;
}

std::size_t NativeFileWatcher::watched_dir_count() const noexcept {
#if defined(__linux__) && !defined(ARGO_FORCE_POLL_WATCH)
    return wd_to_dir_.size();
#else
    return watched_dirs_;
#endif
}

void NativeFileWatcher::request_stop() noexcept {
    if (wake_write_fd_ >= 0) {
        const char byte = 1;
        const ssize_t rc = ::write(wake_write_fd_, &byte, 1);
        (void)rc;
    }
}

#if defined(__linux__) && !defined(ARGO_FORCE_POLL_WATCH)

void NativeFileWatcher::remove_watch_wd(int wd) noexcept {
    const auto it = wd_to_dir_.find(wd);
    if (it != wd_to_dir_.end()) {
        dir_to_wd_.erase(it->second);
        wd_to_dir_.erase(it);
    }
}

void NativeFileWatcher::rename_watched_subtree(const std::filesystem::path& old_prefix,
                                               const std::filesystem::path& new_prefix) {
    std::vector<std::pair<int, std::filesystem::path>> updates;
    for (const auto& [wd, dir] : wd_to_dir_) {
        if (path_has_prefix(dir, old_prefix)) {
            std::error_code ec;
            const auto rel = std::filesystem::relative(dir, old_prefix, ec);
            if (!ec) {
                auto updated = (rel == ".") ? new_prefix : (new_prefix / rel);
                updates.emplace_back(wd, updated.lexically_normal());
            }
        }
    }
    for (const auto& [wd, new_dir] : updates) {
        const auto old_it = wd_to_dir_.find(wd);
        if (old_it != wd_to_dir_.end()) {
            dir_to_wd_.erase(old_it->second);
            old_it->second = new_dir;
            dir_to_wd_[new_dir] = wd;
        }
    }
}

std::expected<void, std::string>
NativeFileWatcher::add_watch_tree(const std::filesystem::path& dir, bool emit_existing_files,
                                  std::set<std::filesystem::path>& batch) {
    std::vector<std::filesystem::path> stack;
    stack.push_back(dir);

    while (!stack.empty()) {
        const std::filesystem::path current = std::move(stack.back());
        stack.pop_back();

        // Check ignore filter against relative path inside roots (never ignoring the root itself).
        bool is_root = false;
        std::filesystem::path rel_for_ignore = current;
        for (const auto& r : roots_) {
            if (current == r) {
                is_root = true;
                break;
            }
            if (path_has_prefix(current, r)) {
                std::error_code ec;
                rel_for_ignore = std::filesystem::relative(current, r, ec);
                break;
            }
        }
        if (!is_root && is_ignored_path(rel_for_ignore, opts_)) {
            continue;
        }

        const int wd = ::inotify_add_watch(inotify_fd_, current.c_str(), kWatchMask);
        if (wd < 0) {
            const int err = errno;
            if (err == ENOSPC) {
                return std::unexpected(
                    std::format("inotify watch limit reached while watching '{}'; "
                                "increase fs.inotify.max_user_watches via sysctl",
                                current.string()));
            }
            if (err == ENOENT || err == ENOTDIR || err == EACCES) {
                continue;
            }
            return std::unexpected(std::format("inotify_add_watch('{}') failed: {}",
                                               current.string(), ::strerror(err)));
        }

        if (const auto prev = wd_to_dir_.find(wd); prev != wd_to_dir_.end()) {
            dir_to_wd_.erase(prev->second);
        }
        wd_to_dir_[wd] = current;
        dir_to_wd_[current] = wd;

        // Enumerate children AFTER installing the watch so files created during the
        // `mkdir -> inotify_add_watch` window are still captured.
        std::error_code ec;
        for (std::filesystem::directory_iterator it(current, ec), end; it != end && !ec;
             it.increment(ec)) {
            std::error_code entry_ec;
            const auto entry_path = it->path();
            if (it->is_symlink(entry_ec) || entry_ec) {
                continue;
            }
            if (it->is_directory(entry_ec) && !entry_ec) {
                stack.push_back(entry_path);
            } else if (emit_existing_files && it->is_regular_file(entry_ec) && !entry_ec) {
                std::filesystem::path rel = entry_path;
                for (const auto& r : roots_) {
                    if (path_has_prefix(entry_path, r)) {
                        std::error_code rec;
                        rel = std::filesystem::relative(entry_path, r, rec);
                        break;
                    }
                }
                if (!is_ignored_path(rel, opts_)) {
                    batch.insert(entry_path);
                }
            }
        }
    }
    return {};
}

std::expected<bool, std::string>
NativeFileWatcher::drain_inotify_events(std::set<std::filesystem::path>& batch) {
    alignas(inotify_event) std::array<char, 16384> buf{};
    bool saw_relevant = false;

    while (true) {
        const ssize_t bytes_read = ::read(inotify_fd_, buf.data(), buf.size());
        if (bytes_read < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                break;
            }
            return std::unexpected(
                std::format("failed to read inotify events: {}", ::strerror(errno)));
        }
        if (bytes_read == 0) {
            break;
        }

        const std::size_t total = static_cast<std::size_t>(bytes_read);
        std::size_t offset = 0;
        while (offset + sizeof(inotify_event) <= total) {
            inotify_event ev{};
            std::memcpy(&ev, buf.data() + offset, sizeof(inotify_event));
            const std::size_t step = sizeof(inotify_event) + static_cast<std::size_t>(ev.len);
            if (offset + step > total) {
                break;
            }

            std::string name;
            if (ev.len > 0) {
                const char* name_ptr = buf.data() + offset + sizeof(inotify_event);
                const std::size_t name_len = ::strnlen(name_ptr, static_cast<std::size_t>(ev.len));
                name.assign(name_ptr, name_len);
            }
            offset += step;

            if ((ev.mask & IN_Q_OVERFLOW) != 0) {
                pending_moves_.clear();
                for (const auto& r : roots_) {
                    if (auto res = add_watch_tree(r, /*emit_existing_files=*/false, batch); !res) {
                        return std::unexpected(std::move(res.error()));
                    }
                    batch.insert(r);
                }
                saw_relevant = true;
                continue;
            }

            if ((ev.mask & (IN_IGNORED | IN_DELETE_SELF)) != 0) {
                remove_watch_wd(ev.wd);
                continue;
            }

            const auto dir_it = wd_to_dir_.find(ev.wd);
            if (dir_it == wd_to_dir_.end()) {
                continue;
            }

            const std::filesystem::path full_path =
                name.empty() ? dir_it->second : (dir_it->second / name);

            std::filesystem::path rel_for_ignore = full_path;
            for (const auto& r : roots_) {
                if (path_has_prefix(full_path, r)) {
                    std::error_code ec;
                    rel_for_ignore = std::filesystem::relative(full_path, r, ec);
                    break;
                }
            }

            const bool is_dir_event = (ev.mask & IN_ISDIR) != 0;
            if (is_dir_event) {
                if ((ev.mask & IN_MOVED_FROM) != 0 && ev.cookie != 0) {
                    pending_moves_[ev.cookie] = full_path;
                } else if ((ev.mask & IN_MOVED_TO) != 0) {
                    const auto move_it =
                        (ev.cookie != 0) ? pending_moves_.find(ev.cookie) : pending_moves_.end();
                    if (move_it != pending_moves_.end()) {
                        const auto old_dir = std::move(move_it->second);
                        pending_moves_.erase(move_it);
                        if (!is_ignored_path(rel_for_ignore, opts_)) {
                            rename_watched_subtree(old_dir, full_path);
                        }
                    } else if (!is_ignored_path(rel_for_ignore, opts_)) {
                        if (auto res =
                                add_watch_tree(full_path, /*emit_existing_files=*/true, batch);
                            !res) {
                            return std::unexpected(std::move(res.error()));
                        }
                    }
                } else if ((ev.mask & IN_CREATE) != 0) {
                    if (!is_ignored_path(rel_for_ignore, opts_)) {
                        if (auto res =
                                add_watch_tree(full_path, /*emit_existing_files=*/true, batch);
                            !res) {
                            return std::unexpected(std::move(res.error()));
                        }
                    }
                }
            }

            if (is_ignored_path(rel_for_ignore, opts_)) {
                continue;
            }

            batch.insert(full_path);
            saw_relevant = true;
        }
    }

    return saw_relevant;
}

std::expected<std::vector<std::filesystem::path>, std::string> NativeFileWatcher::wait_for_batch() {
    using Clock = std::chrono::steady_clock;

    std::set<std::filesystem::path> batch;
    bool debouncing = false;
    Clock::time_point debounce_deadline{};

    const bool has_idle_timeout = (opts_.timeout_ms >= 0);
    const Clock::time_point idle_deadline =
        has_idle_timeout ? (Clock::now() + std::chrono::milliseconds(opts_.timeout_ms))
                         : Clock::time_point{};

    while (true) {
        int poll_timeout_ms = -1;
        if (debouncing) {
            const auto now = Clock::now();
            if (now >= debounce_deadline) {
                break;
            }
            const auto rem =
                std::chrono::duration_cast<std::chrono::milliseconds>(debounce_deadline - now)
                    .count();
            poll_timeout_ms = (rem <= 0) ? 1 : static_cast<int>(std::min<std::int64_t>(rem, 60000));
        } else if (has_idle_timeout) {
            const auto now = Clock::now();
            if (now >= idle_deadline) {
                return std::vector<std::filesystem::path>{};
            }
            const auto rem =
                std::chrono::duration_cast<std::chrono::milliseconds>(idle_deadline - now).count();
            poll_timeout_ms = (rem <= 0) ? 1 : static_cast<int>(std::min<std::int64_t>(rem, 60000));
        }

        std::array<pollfd, 2> pfds = {{
            pollfd{inotify_fd_, POLLIN, 0},
            pollfd{wake_read_fd_, POLLIN, 0},
        }};

        const int rc = ::poll(pfds.data(), static_cast<nfds_t>(pfds.size()), poll_timeout_ms);
        if (rc < 0) {
            if (errno == EINTR) {
                continue;
            }
            return std::unexpected(std::format("poll failed: {}", ::strerror(errno)));
        }

        if ((pfds[1].revents & POLLIN) != 0) {
            drain_pipe_fd(wake_read_fd_);
            return std::vector<std::filesystem::path>{};
        }

        if (rc == 0) {
            if (debouncing) {
                break;
            }
            if (has_idle_timeout && Clock::now() >= idle_deadline) {
                return std::vector<std::filesystem::path>{};
            }
            continue;
        }

        if ((pfds[0].revents & POLLIN) != 0) {
            auto drained = drain_inotify_events(batch);
            if (!drained) {
                return std::unexpected(std::move(drained.error()));
            }
            if (*drained) {
                if (opts_.max_events > 0 && batch.size() >= opts_.max_events) {
                    break;
                }
                if (opts_.debounce_ms == 0) {
                    break;
                }
                debouncing = true;
                debounce_deadline = Clock::now() + std::chrono::milliseconds(opts_.debounce_ms);
            }
        }
    }

    std::vector<std::filesystem::path> result(batch.begin(), batch.end());
    if (opts_.max_events > 0 && result.size() > opts_.max_events) {
        result.resize(opts_.max_events);
    }
    return result;
}

#else

std::map<std::filesystem::path, NativeFileWatcher::FileStamp>
NativeFileWatcher::scan_snapshot(std::size_t& dir_count) const {
    std::map<std::filesystem::path, FileStamp> snap;
    dir_count = 0;

    for (const auto& root : roots_) {
        std::vector<std::filesystem::path> stack;
        stack.push_back(root);
        while (!stack.empty()) {
            const auto current = std::move(stack.back());
            stack.pop_back();

            bool is_root = (current == root);
            std::filesystem::path rel = current;
            if (!is_root) {
                std::error_code rec;
                rel = std::filesystem::relative(current, root, rec);
                if (!rec && is_ignored_path(rel, opts_)) {
                    continue;
                }
            }
            ++dir_count;

            std::error_code ec;
            for (std::filesystem::directory_iterator it(current, ec), end; it != end && !ec;
                 it.increment(ec)) {
                std::error_code eec;
                const auto p = it->path();
                if (it->is_symlink(eec) || eec) {
                    continue;
                }
                if (it->is_directory(eec) && !eec) {
                    stack.push_back(p);
                } else if (it->is_regular_file(eec) && !eec) {
                    std::error_code rec;
                    const auto frel = std::filesystem::relative(p, root, rec);
                    if (!rec && is_ignored_path(frel, opts_)) {
                        continue;
                    }
                    std::error_code tec;
                    const auto mt = it->last_write_time(tec);
                    std::error_code sec;
                    const auto sz = it->file_size(sec);
                    if (!tec && !sec) {
                        snap.emplace(p, FileStamp{mt, sz});
                    }
                }
            }
        }
    }
    return snap;
}

std::expected<std::vector<std::filesystem::path>, std::string> NativeFileWatcher::wait_for_batch() {
    using Clock = std::chrono::steady_clock;

    std::set<std::filesystem::path> batch;
    bool debouncing = false;
    Clock::time_point debounce_deadline{};

    const bool has_idle_timeout = (opts_.timeout_ms >= 0);
    const Clock::time_point idle_deadline =
        has_idle_timeout ? (Clock::now() + std::chrono::milliseconds(opts_.timeout_ms))
                         : Clock::time_point{};

    constexpr int kPollIntervalMs = 50;

    while (true) {
        int wait_ms = kPollIntervalMs;
        if (debouncing) {
            const auto now = Clock::now();
            if (now >= debounce_deadline) {
                break;
            }
            const auto rem =
                std::chrono::duration_cast<std::chrono::milliseconds>(debounce_deadline - now)
                    .count();
            wait_ms = static_cast<int>(std::min<std::int64_t>(std::max<std::int64_t>(rem, 1),
                                                              kPollIntervalMs));
        } else if (has_idle_timeout) {
            const auto now = Clock::now();
            if (now >= idle_deadline) {
                return std::vector<std::filesystem::path>{};
            }
            const auto rem =
                std::chrono::duration_cast<std::chrono::milliseconds>(idle_deadline - now).count();
            wait_ms = static_cast<int>(std::min<std::int64_t>(std::max<std::int64_t>(rem, 1),
                                                              kPollIntervalMs));
        }

        pollfd pfd{wake_read_fd_, POLLIN, 0};
        const int rc = ::poll(&pfd, 1, wait_ms);
        if (rc < 0) {
            if (errno == EINTR) {
                continue;
            }
            return std::unexpected(std::format("poll failed: {}", ::strerror(errno)));
        }
        if ((pfd.revents & POLLIN) != 0) {
            drain_pipe_fd(wake_read_fd_);
            return std::vector<std::filesystem::path>{};
        }

        std::size_t new_dirs = 0;
        auto current = scan_snapshot(new_dirs);
        watched_dirs_ = new_dirs;

        bool changed = false;
        for (const auto& [path, stamp] : current) {
            const auto prev = snapshot_.find(path);
            if (prev == snapshot_.end() || prev->second != stamp) {
                batch.insert(path);
                changed = true;
            }
        }
        for (const auto& [path, _] : snapshot_) {
            if (!current.contains(path)) {
                batch.insert(path);
                changed = true;
            }
        }
        snapshot_ = std::move(current);

        if (changed) {
            if (opts_.max_events > 0 && batch.size() >= opts_.max_events) {
                break;
            }
            if (opts_.debounce_ms == 0) {
                break;
            }
            debouncing = true;
            debounce_deadline = Clock::now() + std::chrono::milliseconds(opts_.debounce_ms);
        } else if (debouncing && Clock::now() >= debounce_deadline) {
            break;
        }
    }

    std::vector<std::filesystem::path> result(batch.begin(), batch.end());
    if (opts_.max_events > 0 && result.size() > opts_.max_events) {
        result.resize(opts_.max_events);
    }
    return result;
}

#endif

FakeFileWatcher::FakeFileWatcher(std::vector<std::vector<std::filesystem::path>> batches)
    : batches_(std::move(batches)) {}

std::expected<std::vector<std::filesystem::path>, std::string> FakeFileWatcher::wait_for_batch() {
    if (stopped_ || next_idx_ >= batches_.size()) {
        return std::vector<std::filesystem::path>{};
    }
    auto batch = batches_[next_idx_++];
    std::ranges::sort(batch);
    const auto dup = std::ranges::unique(batch);
    batch.erase(dup.begin(), dup.end());
    return batch;
}

void FakeFileWatcher::request_stop() noexcept {
    stopped_ = true;
}

std::expected<std::vector<std::filesystem::path>, std::string>
wait_for_changes(std::span<const std::filesystem::path> roots, const WatchOptions& opts) {
    auto watcher = NativeFileWatcher::create(roots, opts);
    if (!watcher) {
        return std::unexpected(std::move(watcher.error()));
    }
    return watcher->wait_for_batch();
}

} // namespace argo::watch
