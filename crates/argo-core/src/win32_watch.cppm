module;

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

export module argo.watch;

import std;
import argo.fs;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.watch` — Win32 implementation)
// Recursive Windows `ReadDirectoryChangesW` overlapped I/O debounced file watcher:
// - Skips `.git`, `target`, `build`, `.argo`, `.cache`, editor/temp files
//   (`*.tmp.*`, `*.swp`, `*.swo`, `*~`, `.#*`, `*.argo-tmp-*`), and optional
//   user glob patterns.
// - Watches full root subtrees natively via `bWatchSubtree = TRUE` (closing the
//   mkdir->watch race window automatically) while tracking active non-ignored
//   directories for `watched_dir_count()`.
// - Zero-CPU idle blocking via `WaitForMultipleObjects` with a manual-reset
//   `CreateEventW` wakeup handle for prompt `request_stop()`.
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

// Recursive Win32 `ReadDirectoryChangesW` watcher backed by overlapped I/O
// and a manual-reset wakeup event.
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
    struct Impl;
    explicit NativeFileWatcher(std::unique_ptr<Impl> impl) noexcept;

    std::unique_ptr<Impl> impl_;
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

// Convenience one-shot helper: installs recursive watches over `roots`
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

constexpr std::array<std::string_view, 5> kDefaultIgnoredDirs = {
    ".git", "target", "build", ".argo", ".cache",
};

constexpr DWORD kNotifyFilter = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME |
                                FILE_NOTIFY_CHANGE_ATTRIBUTES | FILE_NOTIFY_CHANGE_SIZE |
                                FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_CREATION;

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

[[nodiscard]] std::string wide_to_utf8(std::wstring_view ws) {
    if (ws.empty()) {
        return {};
    }
    const int needed = ::WideCharToMultiByte(CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()),
                                             nullptr, 0, nullptr, nullptr);
    if (needed <= 0) {
        return {};
    }
    std::string out(static_cast<std::size_t>(needed), '\0');
    const int written = ::WideCharToMultiByte(CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()),
                                              out.data(), needed, nullptr, nullptr);
    if (written <= 0) {
        return {};
    }
    return out;
}

[[nodiscard]] std::string format_win32_error(DWORD code) {
    LPWSTR msg_buf = nullptr;
    const DWORD flags =
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS;
    const DWORD len = ::FormatMessageW(flags, nullptr, code, 0, reinterpret_cast<LPWSTR>(&msg_buf),
                                       0, nullptr);
    std::string text;
    if (len > 0 && msg_buf != nullptr) {
        std::wstring_view ws(msg_buf, len);
        while (!ws.empty() && (ws.back() == L'\r' || ws.back() == L'\n' || ws.back() == L' ')) {
            ws.remove_suffix(1);
        }
        text = wide_to_utf8(ws);
    }
    if (msg_buf != nullptr) {
        ::LocalFree(msg_buf);
    }
    if (text.empty()) {
        return std::format("Win32 error {}", code);
    }
    return std::format("{} (error {})", text, code);
}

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

struct RootWatch {
    std::filesystem::path root;
    HANDLE dir_handle = INVALID_HANDLE_VALUE;
    HANDLE event_handle = nullptr;
    OVERLAPPED overlapped{};
    alignas(DWORD) std::array<std::byte, 65536> buffer{};
    bool pending = false;

    RootWatch() = default;
    RootWatch(const RootWatch&) = delete;
    RootWatch& operator=(const RootWatch&) = delete;
    RootWatch(RootWatch&&) = delete;
    RootWatch& operator=(RootWatch&&) = delete;

    void close() noexcept {
        if (pending && dir_handle != INVALID_HANDLE_VALUE) {
            (void)::CancelIoEx(dir_handle, &overlapped);
            DWORD transferred = 0;
            (void)::GetOverlappedResult(dir_handle, &overlapped, &transferred, TRUE);
            pending = false;
        }
        if (dir_handle != INVALID_HANDLE_VALUE) {
            (void)::CloseHandle(dir_handle);
            dir_handle = INVALID_HANDLE_VALUE;
        }
        if (event_handle != nullptr) {
            (void)::CloseHandle(event_handle);
            event_handle = nullptr;
        }
    }

    ~RootWatch() {
        close();
    }
};

} // namespace

struct NativeFileWatcher::Impl {
    HANDLE wake_event = nullptr;
    WatchOptions opts = {};
    std::vector<std::unique_ptr<RootWatch>> watches = {};
    std::set<std::filesystem::path> tracked_dirs = {};

    ~Impl() {
        watches.clear();
        if (wake_event != nullptr) {
            (void)::CloseHandle(wake_event);
            wake_event = nullptr;
        }
    }

    void scan_tracked_dirs_under(const std::filesystem::path& root,
                                 const std::filesystem::path& start_dir) {
        std::vector<std::filesystem::path> stack;
        stack.push_back(start_dir);
        while (!stack.empty()) {
            const auto current = std::move(stack.back());
            stack.pop_back();

            if (current != root) {
                std::error_code rec;
                const auto rel = std::filesystem::relative(current, root, rec);
                if (!rec && is_ignored_path(rel, opts)) {
                    continue;
                }
            }
            tracked_dirs.insert(current);

            std::error_code ec;
            for (std::filesystem::directory_iterator it(current, ec), end; it != end && !ec;
                 it.increment(ec)) {
                std::error_code eec;
                if (it->is_symlink(eec) || eec) {
                    continue;
                }
                if (it->is_directory(eec) && !eec) {
                    stack.push_back(it->path().lexically_normal());
                }
            }
        }
    }

    void remove_tracked_subtree(const std::filesystem::path& prefix) {
        for (auto it = tracked_dirs.begin(); it != tracked_dirs.end();) {
            if (path_has_prefix(*it, prefix)) {
                it = tracked_dirs.erase(it);
            } else {
                ++it;
            }
        }
    }

    [[nodiscard]] std::expected<void, std::string> arm_watch(RootWatch& rw) {
        if (::ResetEvent(rw.event_handle) == 0) {
            return std::unexpected(
                std::format("ResetEvent failed: {}", format_win32_error(::GetLastError())));
        }
        rw.overlapped = OVERLAPPED{};
        rw.overlapped.hEvent = rw.event_handle;
        rw.pending = false;

        DWORD bytes_returned = 0;
        const BOOL ok = ::ReadDirectoryChangesW(
            rw.dir_handle, rw.buffer.data(), static_cast<DWORD>(rw.buffer.size()),
            /*bWatchSubtree=*/TRUE, kNotifyFilter, &bytes_returned, &rw.overlapped, nullptr);
        if (ok == 0) {
            const DWORD err = ::GetLastError();
            if (err != ERROR_IO_PENDING) {
                return std::unexpected(std::format("ReadDirectoryChangesW('{}') failed: {}",
                                                   rw.root.string(), format_win32_error(err)));
            }
        }
        rw.pending = true;
        return {};
    }

    [[nodiscard]] std::expected<bool, std::string>
    drain_watch(RootWatch& rw, std::set<std::filesystem::path>& batch) {
        DWORD transferred = 0;
        const BOOL ok = ::GetOverlappedResult(rw.dir_handle, &rw.overlapped, &transferred, FALSE);
        if (ok == 0) {
            const DWORD err = ::GetLastError();
            if (err == ERROR_IO_INCOMPLETE) {
                return false;
            }
            rw.pending = false;
            if (err == ERROR_NOTIFY_ENUM_DIR) {
                // Kernel notification buffer overflow: rescan tree and report root.
                remove_tracked_subtree(rw.root);
                scan_tracked_dirs_under(rw.root, rw.root);
                batch.insert(rw.root);
                if (auto rearm = arm_watch(rw); !rearm) {
                    return std::unexpected(std::move(rearm.error()));
                }
                return true;
            }
            return std::unexpected(std::format("GetOverlappedResult('{}') failed: {}",
                                               rw.root.string(), format_win32_error(err)));
        }

        rw.pending = false;
        bool saw_relevant = false;

        if (transferred == 0) {
            // Zero bytes on completed ReadDirectoryChangesW indicates buffer overflow.
            remove_tracked_subtree(rw.root);
            scan_tracked_dirs_under(rw.root, rw.root);
            batch.insert(rw.root);
            saw_relevant = true;
        } else {
            std::size_t offset = 0;
            while (offset + sizeof(FILE_NOTIFY_INFORMATION) <= static_cast<std::size_t>(transferred)) {
                const auto* info =
                    reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(rw.buffer.data() + offset);
                const std::size_t name_chars = info->FileNameLength / sizeof(WCHAR);
                const std::wstring_view rel_w(info->FileName, name_chars);
                const std::filesystem::path rel_path(rel_w);
                const std::filesystem::path full_path = (rw.root / rel_path).lexically_normal();

                const bool ignored = is_ignored_path(rel_path, opts);
                if (!ignored) {
                    std::error_code dir_ec;
                    const bool currently_dir =
                        std::filesystem::is_directory(full_path, dir_ec) && !dir_ec;

                    if (info->Action == FILE_ACTION_REMOVED ||
                        info->Action == FILE_ACTION_RENAMED_OLD_NAME) {
                        remove_tracked_subtree(full_path);
                        batch.insert(full_path);
                        saw_relevant = true;
                    } else if (currently_dir) {
                        scan_tracked_dirs_under(rw.root, full_path);
                        // On NTFS, modifying a file inside a subdirectory can emit a
                        // `FILE_ACTION_MODIFIED` event on the directory itself. Suppress
                        // pure directory mtime bumps so behavior matches Linux inotify.
                        if (info->Action != FILE_ACTION_MODIFIED) {
                            batch.insert(full_path);
                            saw_relevant = true;
                        }
                    } else {
                        // Ensure ancestor directories up to `rw.root` are reflected in
                        // `tracked_dirs` even if a directory creation event was coalesced.
                        auto parent = full_path.parent_path();
                        while (!parent.empty() && parent != rw.root &&
                               path_has_prefix(parent, rw.root)) {
                            std::error_code pec;
                            const auto prel = std::filesystem::relative(parent, rw.root, pec);
                            if (!pec && !is_ignored_path(prel, opts)) {
                                tracked_dirs.insert(parent);
                            }
                            parent = parent.parent_path();
                        }
                        batch.insert(full_path);
                        saw_relevant = true;
                    }
                }

                if (info->NextEntryOffset == 0) {
                    break;
                }
                offset += info->NextEntryOffset;
            }
        }

        if (auto rearm = arm_watch(rw); !rearm) {
            return std::unexpected(std::move(rearm.error()));
        }
        return saw_relevant;
    }
};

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

NativeFileWatcher::NativeFileWatcher(std::unique_ptr<Impl> impl) noexcept
    : impl_(std::move(impl)) {}

NativeFileWatcher::~NativeFileWatcher() noexcept {
    impl_.reset();
}

NativeFileWatcher::NativeFileWatcher(NativeFileWatcher&& other) noexcept
    : impl_(std::move(other.impl_)) {}

NativeFileWatcher& NativeFileWatcher::operator=(NativeFileWatcher&& other) noexcept {
    if (this != &other) {
        impl_ = std::move(other.impl_);
    }
    return *this;
}

std::expected<NativeFileWatcher, std::string>
NativeFileWatcher::create(std::span<const std::filesystem::path> roots, WatchOptions opts) {
    if (roots.empty()) {
        return std::unexpected("watch requires at least one root path");
    }
    if (roots.size() > static_cast<std::size_t>(MAXIMUM_WAIT_OBJECTS - 1)) {
        return std::unexpected(
            std::format("too many watch roots ({}); Windows supports at most {}", roots.size(),
                        MAXIMUM_WAIT_OBJECTS - 1));
    }

    auto impl = std::make_unique<Impl>();
    impl->opts = std::move(opts);
    impl->wake_event = ::CreateEventW(nullptr, /*bManualReset=*/TRUE, /*bInitialState=*/FALSE,
                                      nullptr);
    if (impl->wake_event == nullptr) {
        return std::unexpected(
            std::format("CreateEventW(wake) failed: {}", format_win32_error(::GetLastError())));
    }

    for (const auto& root : roots) {
        std::error_code ec;
        auto norm = std::filesystem::weakly_canonical(root, ec);
        if (ec) {
            norm = root.lexically_normal();
        }
        const auto is_dir = argo::fs::is_directory(norm);
        if (!is_dir) {
            return std::unexpected(is_dir.error());
        }
        if (!*is_dir) {
            return std::unexpected(
                std::format("watch root '{}' is not an existing directory", root.string()));
        }

        auto rw = std::make_unique<RootWatch>();
        rw->root = std::move(norm);
        rw->dir_handle = ::CreateFileW(
            rw->root.c_str(), FILE_LIST_DIRECTORY,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
            FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
        if (rw->dir_handle == INVALID_HANDLE_VALUE) {
            return std::unexpected(std::format("CreateFileW('{}') failed: {}", rw->root.string(),
                                               format_win32_error(::GetLastError())));
        }

        rw->event_handle =
            ::CreateEventW(nullptr, /*bManualReset=*/TRUE, /*bInitialState=*/FALSE, nullptr);
        if (rw->event_handle == nullptr) {
            return std::unexpected(std::format("CreateEventW(watch) failed: {}",
                                               format_win32_error(::GetLastError())));
        }

        impl->scan_tracked_dirs_under(rw->root, rw->root);
        if (auto armed = impl->arm_watch(*rw); !armed) {
            return std::unexpected(std::move(armed.error()));
        }
        impl->watches.push_back(std::move(rw));
    }

    return NativeFileWatcher(std::move(impl));
}

std::size_t NativeFileWatcher::watched_dir_count() const noexcept {
    return impl_ ? impl_->tracked_dirs.size() : 0;
}

void NativeFileWatcher::request_stop() noexcept {
    if (impl_ && impl_->wake_event != nullptr) {
        (void)::SetEvent(impl_->wake_event);
    }
}

std::expected<std::vector<std::filesystem::path>, std::string>
NativeFileWatcher::wait_for_batch() {
    if (!impl_) {
        return std::vector<std::filesystem::path>{};
    }

    using Clock = std::chrono::steady_clock;

    std::vector<HANDLE> wait_handles;
    wait_handles.reserve(1 + impl_->watches.size());
    wait_handles.push_back(impl_->wake_event);
    for (const auto& rw : impl_->watches) {
        wait_handles.push_back(rw->event_handle);
    }

    std::set<std::filesystem::path> batch;
    bool debouncing = false;
    Clock::time_point debounce_deadline{};

    const bool has_idle_timeout = (impl_->opts.timeout_ms >= 0);
    const Clock::time_point idle_deadline =
        has_idle_timeout ? (Clock::now() + std::chrono::milliseconds(impl_->opts.timeout_ms))
                         : Clock::time_point{};

    while (true) {
        DWORD wait_ms = INFINITE;
        if (debouncing) {
            const auto now = Clock::now();
            if (now >= debounce_deadline) {
                break;
            }
            const auto rem =
                std::chrono::duration_cast<std::chrono::milliseconds>(debounce_deadline - now)
                    .count();
            wait_ms =
                (rem <= 0) ? 1 : static_cast<DWORD>(std::min<std::int64_t>(rem, 60000));
        } else if (has_idle_timeout) {
            const auto now = Clock::now();
            if (now >= idle_deadline) {
                return std::vector<std::filesystem::path>{};
            }
            const auto rem =
                std::chrono::duration_cast<std::chrono::milliseconds>(idle_deadline - now).count();
            wait_ms =
                (rem <= 0) ? 1 : static_cast<DWORD>(std::min<std::int64_t>(rem, 60000));
        }

        const DWORD rc = ::WaitForMultipleObjects(static_cast<DWORD>(wait_handles.size()),
                                                  wait_handles.data(), /*bWaitAll=*/FALSE, wait_ms);
        if (rc == WAIT_FAILED) {
            return std::unexpected(std::format("WaitForMultipleObjects failed: {}",
                                               format_win32_error(::GetLastError())));
        }

        if (rc == WAIT_OBJECT_0) {
            (void)::ResetEvent(impl_->wake_event);
            return std::vector<std::filesystem::path>{};
        }

        if (rc == WAIT_TIMEOUT) {
            if (debouncing) {
                break;
            }
            if (has_idle_timeout && Clock::now() >= idle_deadline) {
                return std::vector<std::filesystem::path>{};
            }
            continue;
        }

        if (rc > WAIT_OBJECT_0 && rc < WAIT_OBJECT_0 + static_cast<DWORD>(wait_handles.size())) {
            bool saw_any_relevant = false;
            // Check every watch handle that is signaled so no root starves another.
            for (const auto& rw : impl_->watches) {
                if (::WaitForSingleObject(rw->event_handle, 0) == WAIT_OBJECT_0) {
                    auto drained = impl_->drain_watch(*rw, batch);
                    if (!drained) {
                        return std::unexpected(std::move(drained.error()));
                    }
                    if (*drained) {
                        saw_any_relevant = true;
                    }
                }
            }

            if (saw_any_relevant) {
                if (impl_->opts.max_events > 0 && batch.size() >= impl_->opts.max_events) {
                    break;
                }
                if (impl_->opts.debounce_ms == 0) {
                    break;
                }
                debouncing = true;
                debounce_deadline =
                    Clock::now() + std::chrono::milliseconds(impl_->opts.debounce_ms);
            }
        }
    }

    std::vector<std::filesystem::path> result(batch.begin(), batch.end());
    if (impl_->opts.max_events > 0 && result.size() > impl_->opts.max_events) {
        result.resize(impl_->opts.max_events);
    }
    return result;
}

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
