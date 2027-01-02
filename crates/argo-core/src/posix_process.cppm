module;

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#ifdef __linux__
#include <sched.h>
#endif

#ifdef __APPLE__
#include <crt_externs.h>
#else
extern "C" char** environ;
#endif

export module argo.process.native;

import std;
import argo.process;

// ---------------------------------------------------------------------------
// Public API (`argo.process.native` — POSIX implementation)
// Direct OS process runner using `posix_spawnp` + `pipe2(O_CLOEXEC)` + `poll`:
// - Bypasses `/bin/sh -c` completely (faster & immune to shell injection).
// - Applies `CommandSpec::env_overrides` via an isolated per-call `envp`
//   array without mutating process-global `environ` (100% thread-safe).
// - Buffers combined stdout+stderr when `CommandSpec::capture_output == true`,
//   or multiplexes separate stdout/stderr pipes via `poll()` when
//   `CommandSpec::capture_stderr_separately == true` (deadlock-free for >64 KiB).
// ---------------------------------------------------------------------------

export namespace argo::process {

class NativeProcessRunner final : public ProcessRunner {
  public:
    [[nodiscard]] std::expected<ProcessResult, std::string> run(const CommandSpec& spec) override;
};

} // namespace argo::process

// ---------------------------------------------------------------------------
// Implementation
// ---------------------------------------------------------------------------

namespace argo::process {

namespace {

struct FdGuard {
    int fd = -1;

    FdGuard() = default;
    FdGuard(const FdGuard&) = delete;
    FdGuard& operator=(const FdGuard&) = delete;
    FdGuard(FdGuard&&) = delete;
    FdGuard& operator=(FdGuard&&) = delete;

    ~FdGuard() {
        close_now();
    }
    void close_now() noexcept {
        if (fd >= 0) {
            ::close(fd);
            fd = -1;
        }
    }
};

struct SpawnActionsGuard {
    posix_spawn_file_actions_t actions{};
    bool active = false;

    SpawnActionsGuard() = default;
    SpawnActionsGuard(const SpawnActionsGuard&) = delete;
    SpawnActionsGuard& operator=(const SpawnActionsGuard&) = delete;
    SpawnActionsGuard(SpawnActionsGuard&&) = delete;
    SpawnActionsGuard& operator=(SpawnActionsGuard&&) = delete;

    [[nodiscard]] int init() noexcept {
        const int rc = ::posix_spawn_file_actions_init(&actions);
        active = (rc == 0);
        return rc;
    }

    ~SpawnActionsGuard() {
        if (active) {
            ::posix_spawn_file_actions_destroy(&actions);
        }
    }
};

#ifdef __linux__
struct ThreadAffinityGuard {
    cpu_set_t saved_set{};
    bool active = false;

    ThreadAffinityGuard() = default;
    ThreadAffinityGuard(const ThreadAffinityGuard&) = delete;
    ThreadAffinityGuard& operator=(const ThreadAffinityGuard&) = delete;
    ThreadAffinityGuard(ThreadAffinityGuard&&) = delete;
    ThreadAffinityGuard& operator=(ThreadAffinityGuard&&) = delete;

    [[nodiscard]] std::expected<void, std::string> apply(std::string_view spec) {
        const auto cpus = parse_cpu_list(spec);
        if (!cpus) {
            return std::unexpected(cpus.error());
        }
        cpu_set_t target_set;
        CPU_ZERO(&target_set);
        for (const int cpu : *cpus) {
            if (cpu < 0 || cpu >= CPU_SETSIZE) {
                return std::unexpected(
                    std::format("CPU index {} out of range (max {})", cpu, CPU_SETSIZE - 1));
            }
            CPU_SET(static_cast<std::size_t>(cpu), &target_set);
        }
        CPU_ZERO(&saved_set);
        if (::sched_getaffinity(0, sizeof(cpu_set_t), &saved_set) != 0) {
            return std::unexpected(
                std::format("sched_getaffinity failed: {}", ::strerror(errno)));
        }
        if (::sched_setaffinity(0, sizeof(cpu_set_t), &target_set) != 0) {
            return std::unexpected(
                std::format("sched_setaffinity('{}') failed: {}", spec, ::strerror(errno)));
        }
        active = true;
        return {};
    }

    void restore() noexcept {
        if (active) {
            (void)::sched_setaffinity(0, sizeof(cpu_set_t), &saved_set);
            active = false;
        }
    }

    ~ThreadAffinityGuard() {
        restore();
    }
};
#endif

[[nodiscard]] char** host_environ() noexcept {
#ifdef __APPLE__
    char*** env_ptr = ::_NSGetEnviron();
    return env_ptr != nullptr ? *env_ptr : nullptr;
#else
    return ::environ;
#endif
}

[[nodiscard]] int create_cloexec_pipe(int fds[2]) noexcept {
#ifdef __linux__
    return ::pipe2(fds, O_CLOEXEC);
#else
    if (::pipe(fds) != 0) {
        return -1;
    }
    if (::fcntl(fds[0], F_SETFD, FD_CLOEXEC) != 0 || ::fcntl(fds[1], F_SETFD, FD_CLOEXEC) != 0) {
        const int saved = errno;
        ::close(fds[0]);
        ::close(fds[1]);
        fds[0] = -1;
        fds[1] = -1;
        errno = saved;
        return -1;
    }
    return 0;
#endif
}

[[nodiscard]] bool set_nonblocking(int fd) noexcept {
    const int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags < 0) {
        return false;
    }
    return ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}

void drain_nonblocking_pipe(FdGuard& guard, pollfd& pfd, std::string& target, int& open_pipes,
                            std::span<char> buf) {
    while (true) {
        const ssize_t n = ::read(guard.fd, buf.data(), buf.size());
        if (n > 0) {
            target.append(buf.data(), static_cast<std::size_t>(n));
        } else if (n == 0) {
            guard.close_now();
            pfd.fd = -1;
            --open_pipes;
            return;
        } else if (errno == EINTR) {
            continue;
        } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
            return;
        } else {
            guard.close_now();
            pfd.fd = -1;
            --open_pipes;
            return;
        }
    }
}

} // namespace

std::expected<ProcessResult, std::string> NativeProcessRunner::run(const CommandSpec& spec) {
    if (spec.args.empty()) {
        return std::unexpected("cannot execute empty command");
    }

#ifndef __linux__
    if (spec.cpu_affinity.has_value()) {
        return std::unexpected("--pin CPU affinity is currently supported on Linux only");
    }
#endif

    SpawnActionsGuard actions;
    if (const int rc = actions.init(); rc != 0) {
        return std::unexpected(
            std::format("posix_spawn_file_actions_init failed: {}", ::strerror(rc)));
    }

    std::string cwd_str;
    if (spec.working_dir) {
        cwd_str = spec.working_dir->string();
        if (const int rc =
                ::posix_spawn_file_actions_addchdir_np(&actions.actions, cwd_str.c_str());
            rc != 0) {
            return std::unexpected(
                std::format("failed to set working directory '{}': {}", cwd_str, ::strerror(rc)));
        }
    }

    FdGuard out_read;
    FdGuard out_write;
    FdGuard err_read;
    FdGuard err_write;

    if (spec.capture_stderr_separately) {
        int out_fds[2]{-1, -1};
        int err_fds[2]{-1, -1};
        // `O_CLOEXEC` is essential under multithreading so concurrent spawns in
        // sibling worker threads never inherit open pipe write ends.
        if (create_cloexec_pipe(out_fds) != 0) {
            return std::unexpected(std::format("pipe(stdout) failed: {}", ::strerror(errno)));
        }
        out_read.fd = out_fds[0];
        out_write.fd = out_fds[1];

        if (create_cloexec_pipe(err_fds) != 0) {
            return std::unexpected(std::format("pipe(stderr) failed: {}", ::strerror(errno)));
        }
        err_read.fd = err_fds[0];
        err_write.fd = err_fds[1];

        if (const int rc =
                ::posix_spawn_file_actions_adddup2(&actions.actions, out_write.fd, STDOUT_FILENO);
            rc != 0) {
            return std::unexpected(std::format("adddup2(stdout) failed: {}", ::strerror(rc)));
        }
        if (const int rc =
                ::posix_spawn_file_actions_adddup2(&actions.actions, err_write.fd, STDERR_FILENO);
            rc != 0) {
            return std::unexpected(std::format("adddup2(stderr) failed: {}", ::strerror(rc)));
        }
    } else if (spec.capture_output) {
        int fds[2]{-1, -1};
        if (create_cloexec_pipe(fds) != 0) {
            return std::unexpected(std::format("pipe failed: {}", ::strerror(errno)));
        }
        out_read.fd = fds[0];
        out_write.fd = fds[1];

        // `dup2` clears FD_CLOEXEC on fd 1 & 2 in the child while keeping `fds[0]/[1]` closed.
        if (const int rc =
                ::posix_spawn_file_actions_adddup2(&actions.actions, out_write.fd, STDOUT_FILENO);
            rc != 0) {
            return std::unexpected(std::format("adddup2(stdout) failed: {}", ::strerror(rc)));
        }
        if (const int rc =
                ::posix_spawn_file_actions_adddup2(&actions.actions, out_write.fd, STDERR_FILENO);
            rc != 0) {
            return std::unexpected(std::format("adddup2(stderr) failed: {}", ::strerror(rc)));
        }
    }

    std::vector<std::string> owned = spec.args;
    std::vector<char*> argv;
    argv.reserve(owned.size() + 1);
    for (auto& s : owned) {
        argv.push_back(s.data());
    }
    argv.push_back(nullptr);

    // Construct an isolated environment block when `env_overrides` is non-empty
    // instead of mutating process-global `environ` via `setenv`.
    std::vector<std::string> env_storage;
    std::vector<char*> envp_vec;
    char** const current_env = host_environ();
    char* const* envp = current_env;
    if (!spec.env_overrides.empty()) {
        std::map<std::string, std::string> merged_env;
        if (current_env != nullptr) {
            for (char** ep = current_env; *ep != nullptr; ++ep) {
                const std::string_view entry(*ep);
                const std::size_t eq = entry.find('=');
                if (eq != std::string_view::npos) {
                    merged_env.emplace(std::string(entry.substr(0, eq)),
                                       std::string(entry.substr(eq + 1)));
                }
            }
        }
        for (const auto& [key, val] : spec.env_overrides) {
            merged_env.insert_or_assign(key, val);
        }
        env_storage.reserve(merged_env.size());
        for (const auto& [key, val] : merged_env) {
            env_storage.push_back(key + "=" + val);
        }
        envp_vec.reserve(env_storage.size() + 1);
        for (auto& entry : env_storage) {
            envp_vec.push_back(entry.data());
        }
        envp_vec.push_back(nullptr);
        envp = envp_vec.data();
    }

    pid_t pid = -1;
    int spawn_rc = 0;
    {
#ifdef __linux__
        ThreadAffinityGuard affinity_guard;
        if (spec.cpu_affinity.has_value()) {
            if (auto aff = affinity_guard.apply(*spec.cpu_affinity); !aff) {
                return std::unexpected(aff.error());
            }
        }
#endif
        spawn_rc = ::posix_spawnp(&pid, argv[0], &actions.actions, nullptr, argv.data(), envp);
    }
    // Parent MUST close write ends immediately so `read()`/`poll()` see EOF on child exit.
    out_write.close_now();
    err_write.close_now();

    if (spawn_rc != 0) {
        return std::unexpected(
            std::format("failed to spawn '{}': {}", spec.args[0], ::strerror(spawn_rc)));
    }

    std::string output;
    std::string stdout_output;
    std::string stderr_output;

    if (spec.capture_stderr_separately) {
        if (!set_nonblocking(out_read.fd) || !set_nonblocking(err_read.fd)) {
            out_read.close_now();
            err_read.close_now();
            int dummy_status = 0;
            while (::waitpid(pid, &dummy_status, 0) < 0 && errno == EINTR) {
            }
            return std::unexpected(std::format("fcntl(O_NONBLOCK) failed: {}", ::strerror(errno)));
        }

        std::array<pollfd, 2> pfds = {{
            pollfd{out_read.fd, POLLIN, 0},
            pollfd{err_read.fd, POLLIN, 0},
        }};
        int open_pipes = 2;
        std::array<char, 4096> buf{};

        while (open_pipes > 0) {
            const int poll_rc = ::poll(pfds.data(), static_cast<nfds_t>(pfds.size()), -1);
            if (poll_rc < 0) {
                if (errno == EINTR) {
                    continue;
                }
                break;
            }
            if (pfds[0].fd >= 0 &&
                (pfds[0].revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL)) != 0) {
                drain_nonblocking_pipe(out_read, pfds[0], stdout_output, open_pipes, buf);
            }
            if (pfds[1].fd >= 0 &&
                (pfds[1].revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL)) != 0) {
                drain_nonblocking_pipe(err_read, pfds[1], stderr_output, open_pipes, buf);
            }
        }
        out_read.close_now();
        err_read.close_now();

        output.reserve(stdout_output.size() + stderr_output.size());
        output.append(stdout_output);
        output.append(stderr_output);
    } else if (spec.capture_output) {
        std::array<char, 4096> buf{};
        while (true) {
            const ssize_t n = ::read(out_read.fd, buf.data(), buf.size());
            if (n > 0) {
                output.append(buf.data(), static_cast<std::size_t>(n));
            } else if (n == 0) {
                break;
            } else if (errno != EINTR) {
                break;
            }
        }
        out_read.close_now();
    }

    int status = 0;
    while (::waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            return std::unexpected(std::format("waitpid failed: {}", ::strerror(errno)));
        }
    }

    int exit_code = 1;
    if (WIFEXITED(status)) {
        exit_code = WEXITSTATUS(status);
    } else if (WIFSIGNALED(status)) {
        exit_code = 128 + WTERMSIG(status);
    }
    return ProcessResult{exit_code, std::move(output), std::move(stdout_output),
                         std::move(stderr_output)};
}

} // namespace argo::process
