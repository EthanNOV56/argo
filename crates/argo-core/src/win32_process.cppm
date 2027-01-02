module;

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

export module argo.process.native;

import std;
import argo.process;

// ---------------------------------------------------------------------------
// Public API (`argo.process.native` — Win32 implementation)
// Direct OS process runner using Win32 `CreateProcessW`:
// - Bypasses `cmd.exe /c` completely (faster & immune to shell injection).
// - Full UTF-8 <-> UTF-16 conversion and `CommandLineToArgvW`-compliant quoting.
// - Thread-safe handle inheritance via `STARTUPINFOEXW` +
//   `PROC_THREAD_ATTRIBUTE_HANDLE_LIST` (no handle leaks across parallel workers).
// - Deadlock-free >64 KiB stdout/stderr capture using concurrent `std::jthread`
//   pipe readers when `CommandSpec::capture_stderr_separately == true`.
// - Isolated Unicode environment block (`CREATE_UNICODE_ENVIRONMENT`) with
//   case-insensitive key merging (never mutating parent environment).
// - Job Object (`JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE`) to reap orphaned child
//   trees cleanly, degrading gracefully on restricted nested-job sandboxes.
// - `CREATE_SUSPENDED` + `SetProcessAffinityMask` for `CommandSpec::cpu_affinity`.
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

struct HandleGuard {
    HANDLE handle = nullptr;

    HandleGuard() = default;
    explicit HandleGuard(HANDLE h) noexcept : handle(h) {}
    HandleGuard(const HandleGuard&) = delete;
    HandleGuard& operator=(const HandleGuard&) = delete;

    HandleGuard(HandleGuard&& other) noexcept : handle(std::exchange(other.handle, nullptr)) {}
    HandleGuard& operator=(HandleGuard&& other) noexcept {
        if (this != &other) {
            close_now();
            handle = std::exchange(other.handle, nullptr);
        }
        return *this;
    }

    ~HandleGuard() {
        close_now();
    }

    [[nodiscard]] bool valid() const noexcept {
        return handle != nullptr && handle != INVALID_HANDLE_VALUE;
    }

    void close_now() noexcept {
        if (valid()) {
            (void)::CloseHandle(handle);
        }
        handle = nullptr;
    }
};

struct ProcThreadAttrGuard {
    std::vector<std::byte> storage;
    LPPROC_THREAD_ATTRIBUTE_LIST list = nullptr;

    ProcThreadAttrGuard() = default;
    ProcThreadAttrGuard(const ProcThreadAttrGuard&) = delete;
    ProcThreadAttrGuard& operator=(const ProcThreadAttrGuard&) = delete;
    ProcThreadAttrGuard(ProcThreadAttrGuard&&) = delete;
    ProcThreadAttrGuard& operator=(ProcThreadAttrGuard&&) = delete;

    ~ProcThreadAttrGuard() {
        if (list != nullptr) {
            ::DeleteProcThreadAttributeList(list);
            list = nullptr;
        }
    }

    [[nodiscard]] DWORD init(DWORD attr_count) {
        SIZE_T bytes = 0;
        (void)::InitializeProcThreadAttributeList(nullptr, attr_count, 0, &bytes);
        if (bytes == 0) {
            return ::GetLastError();
        }
        storage.resize(bytes);
        auto* raw = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
        if (::InitializeProcThreadAttributeList(raw, attr_count, 0, &bytes) == 0) {
            return ::GetLastError();
        }
        list = raw;
        return ERROR_SUCCESS;
    }
};

struct EnvStringsGuard {
    LPWCH block = nullptr;

    EnvStringsGuard() = default;
    explicit EnvStringsGuard(LPWCH ptr) noexcept : block(ptr) {}
    EnvStringsGuard(const EnvStringsGuard&) = delete;
    EnvStringsGuard& operator=(const EnvStringsGuard&) = delete;
    EnvStringsGuard(EnvStringsGuard&&) = delete;
    EnvStringsGuard& operator=(EnvStringsGuard&&) = delete;

    ~EnvStringsGuard() {
        if (block != nullptr) {
            (void)::FreeEnvironmentStringsW(block);
        }
    }
};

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

[[nodiscard]] std::expected<std::wstring, std::string> utf8_to_wide(std::string_view s) {
    if (s.empty()) {
        return std::wstring{};
    }
    const int needed =
        ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (needed <= 0) {
        return std::unexpected(
            std::format("UTF-8 to UTF-16 conversion failed (Win32 error {})", ::GetLastError()));
    }
    std::wstring out(static_cast<std::size_t>(needed), L'\0');
    const int written = ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()),
                                              out.data(), needed);
    if (written <= 0) {
        return std::unexpected(
            std::format("UTF-8 to UTF-16 conversion failed (Win32 error {})", ::GetLastError()));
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

// Case-insensitive ordinal comparator required by Windows Unicode environment blocks.
struct WinEnvKeyLess {
    bool operator()(const std::wstring& a, const std::wstring& b) const noexcept {
        return ::CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(),
                                      static_cast<int>(b.size()), TRUE) == CSTR_LESS_THAN;
    }
};

[[nodiscard]] std::expected<std::vector<wchar_t>, std::string>
build_unicode_env_block(const std::map<std::string, std::string>& overrides) {
    std::map<std::wstring, std::wstring, WinEnvKeyLess> merged;

    EnvStringsGuard env_guard(::GetEnvironmentStringsW());
    if (env_guard.block != nullptr) {
        const wchar_t* cur = env_guard.block;
        while (*cur != L'\0') {
            const std::wstring_view entry(cur);
            cur += entry.size() + 1;
            // Start searching at index 1 to preserve special drive-cwd entries like `=C:=C:\dir`.
            const std::size_t eq = (entry.size() > 1) ? entry.find(L'=', 1) : std::wstring_view::npos;
            if (eq != std::wstring_view::npos) {
                merged.emplace(std::wstring(entry.substr(0, eq)),
                               std::wstring(entry.substr(eq + 1)));
            }
        }
    }

    for (const auto& [key, val] : overrides) {
        auto wkey = utf8_to_wide(key);
        if (!wkey) {
            return std::unexpected(wkey.error());
        }
        auto wval = utf8_to_wide(val);
        if (!wval) {
            return std::unexpected(wval.error());
        }
        merged.insert_or_assign(std::move(*wkey), std::move(*wval));
    }

    std::vector<wchar_t> block;
    for (const auto& [k, v] : merged) {
        block.insert(block.end(), k.begin(), k.end());
        block.push_back(L'=');
        block.insert(block.end(), v.begin(), v.end());
        block.push_back(L'\0');
    }
    if (block.empty()) {
        block.push_back(L'\0');
    }
    block.push_back(L'\0');
    return block;
}

void drain_pipe_handle(HANDLE h, std::string& target) {
    if (h == nullptr || h == INVALID_HANDLE_VALUE) {
        return;
    }
    std::array<char, 8192> buf{};
    while (true) {
        DWORD bytes_read = 0;
        const BOOL ok = ::ReadFile(h, buf.data(), static_cast<DWORD>(buf.size()), &bytes_read,
                                   nullptr);
        if (bytes_read > 0) {
            target.append(buf.data(), static_cast<std::size_t>(bytes_read));
        }
        if (ok == 0 || bytes_read == 0) {
            break;
        }
    }
}

// Coordinates handle inheritance across concurrent threads:
// - Captured spawns hold a shared lock (fully parallel) because
//   `PROC_THREAD_ATTRIBUTE_HANDLE_LIST` strictly limits inherited handles.
// - Uncaptured passthrough spawns hold an exclusive lock solely across the
//   brief `CreateProcessW` call so they never inherit another thread's transient
//   pipe write ends.
[[nodiscard]] std::shared_mutex& spawn_inherit_mutex() {
    static std::shared_mutex mtx;
    return mtx;
}

} // namespace

std::expected<ProcessResult, std::string> NativeProcessRunner::run(const CommandSpec& spec) {
    if (spec.args.empty()) {
        return std::unexpected("cannot execute empty command");
    }

    // Validate CPU affinity before spawning any OS resources.
    DWORD_PTR affinity_mask = 0;
    if (spec.cpu_affinity.has_value()) {
        const auto cpus = parse_cpu_list(*spec.cpu_affinity);
        if (!cpus) {
            return std::unexpected(cpus.error());
        }
        constexpr int kMaxBits = static_cast<int>(sizeof(DWORD_PTR) * 8);
        for (const int cpu : *cpus) {
            if (cpu < 0 || cpu >= kMaxBits) {
                return std::unexpected(
                    std::format("CPU index {} out of range (max {})", cpu, kMaxBits - 1));
            }
            affinity_mask |= (DWORD_PTR{1} << static_cast<unsigned>(cpu));
        }
        DWORD_PTR proc_mask = 0;
        DWORD_PTR sys_mask = 0;
        if (::GetProcessAffinityMask(::GetCurrentProcess(), &proc_mask, &sys_mask) != 0) {
            if ((affinity_mask & sys_mask) != affinity_mask) {
                return std::unexpected(
                    std::format("CPU affinity '{}' contains CPU(s) outside system affinity mask",
                                *spec.cpu_affinity));
            }
        }
    }

    // Build UTF-16 mutable command line buffer.
    auto wcmd = utf8_to_wide(join_win32_command(spec.args));
    if (!wcmd) {
        return std::unexpected(wcmd.error());
    }
    std::vector<wchar_t> cmd_buf(wcmd->begin(), wcmd->end());
    cmd_buf.push_back(L'\0');

    // Optional working directory.
    std::wstring wcwd;
    LPCWSTR cwd_ptr = nullptr;
    if (spec.working_dir) {
        wcwd = spec.working_dir->wstring();
        cwd_ptr = wcwd.c_str();
    }

    // Optional isolated Unicode environment block.
    std::vector<wchar_t> env_block;
    LPVOID env_ptr = nullptr;
    DWORD creation_flags = 0;
    if (!spec.env_overrides.empty()) {
        auto built = build_unicode_env_block(spec.env_overrides);
        if (!built) {
            return std::unexpected(std::move(built.error()));
        }
        env_block = std::move(*built);
        env_ptr = env_block.data();
        creation_flags |= CREATE_UNICODE_ENVIRONMENT;
    }

    // Create Job Object with KILL_ON_JOB_CLOSE so orphaned child trees are reaped.
    HandleGuard job(::CreateJobObjectW(nullptr, nullptr));
    if (job.valid()) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
        jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (::SetInformationJobObject(job.handle, JobObjectExtendedLimitInformation, &jeli,
                                      sizeof(jeli)) == 0) {
            job.close_now();
        }
    }

    const bool start_suspended = job.valid() || spec.cpu_affinity.has_value();
    if (start_suspended) {
        creation_flags |= CREATE_SUSPENDED;
    }

    const bool capturing = spec.capture_stderr_separately || spec.capture_output;

    HandleGuard out_read;
    HandleGuard out_write;
    HandleGuard err_read;
    HandleGuard err_write;
    HandleGuard nul_in;
    ProcThreadAttrGuard attr_guard;
    std::vector<HANDLE> inherit_handles;

    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof(STARTUPINFOEXW);

    if (capturing) {
        SECURITY_ATTRIBUTES sa{};
        sa.nLength = sizeof(SECURITY_ATTRIBUTES);
        sa.bInheritHandle = FALSE;

        HANDLE h_out_r = nullptr;
        HANDLE h_out_w = nullptr;
        if (::CreatePipe(&h_out_r, &h_out_w, &sa, 0) == 0) {
            return std::unexpected(
                std::format("CreatePipe(stdout) failed: {}", format_win32_error(::GetLastError())));
        }
        out_read = HandleGuard(h_out_r);
        out_write = HandleGuard(h_out_w);

        if (spec.capture_stderr_separately) {
            HANDLE h_err_r = nullptr;
            HANDLE h_err_w = nullptr;
            if (::CreatePipe(&h_err_r, &h_err_w, &sa, 0) == 0) {
                return std::unexpected(std::format("CreatePipe(stderr) failed: {}",
                                                   format_win32_error(::GetLastError())));
            }
            err_read = HandleGuard(h_err_r);
            err_write = HandleGuard(h_err_w);
        }

        // Provide a valid inheritable NUL stdin handle so STARTF_USESTDHANDLES +
        // PROC_THREAD_ATTRIBUTE_HANDLE_LIST never fails on redirected/missing parent stdin.
        HANDLE h_nul = ::CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                     &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h_nul != INVALID_HANDLE_VALUE) {
            nul_in = HandleGuard(h_nul);
        }

        if (const DWORD attr_err = attr_guard.init(1); attr_err != ERROR_SUCCESS) {
            return std::unexpected(std::format("InitializeProcThreadAttributeList failed: {}",
                                               format_win32_error(attr_err)));
        }
        creation_flags |= EXTENDED_STARTUPINFO_PRESENT;
        si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        si.StartupInfo.hStdInput = nul_in.valid() ? nul_in.handle : nullptr;
        si.StartupInfo.hStdOutput = out_write.handle;
        si.StartupInfo.hStdError =
            spec.capture_stderr_separately ? err_write.handle : out_write.handle;

        if (nul_in.valid()) {
            inherit_handles.push_back(nul_in.handle);
        }
        inherit_handles.push_back(out_write.handle);
        if (spec.capture_stderr_separately) {
            inherit_handles.push_back(err_write.handle);
        }
    }

    PROCESS_INFORMATION pi{};
    BOOL created = FALSE;
    DWORD spawn_err = ERROR_SUCCESS;

    if (capturing) {
        std::shared_lock lock(spawn_inherit_mutex());
        // Always close parent-side inheritable handles BEFORE `lock` unwinds
        // (including on early error returns) so no sibling passthrough spawn can
        // ever inherit them and pipe readers see EOF on child exit.
        struct InheritHandlesCloser {
            HandleGuard& nul;
            HandleGuard& out_w;
            HandleGuard& err_w;
            ~InheritHandlesCloser() {
                nul.close_now();
                out_w.close_now();
                err_w.close_now();
            }
        } closer{nul_in, out_write, err_write};

        for (HANDLE h : inherit_handles) {
            if (::SetHandleInformation(h, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT) == 0) {
                return std::unexpected(std::format("SetHandleInformation failed: {}",
                                                   format_win32_error(::GetLastError())));
            }
        }
        if (::UpdateProcThreadAttribute(attr_guard.list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                        inherit_handles.data(),
                                        inherit_handles.size() * sizeof(HANDLE), nullptr,
                                        nullptr) == 0) {
            return std::unexpected(std::format("UpdateProcThreadAttribute failed: {}",
                                               format_win32_error(::GetLastError())));
        }
        si.lpAttributeList = attr_guard.list;

        created = ::CreateProcessW(nullptr, cmd_buf.data(), nullptr, nullptr, TRUE, creation_flags,
                                   env_ptr, cwd_ptr, &si.StartupInfo, &pi);
        if (created == 0) {
            spawn_err = ::GetLastError();
        }
    } else {
        std::unique_lock lock(spawn_inherit_mutex());
        STARTUPINFOW plain_si{};
        plain_si.cb = sizeof(STARTUPINFOW);
        created = ::CreateProcessW(nullptr, cmd_buf.data(), nullptr, nullptr, TRUE, creation_flags,
                                   env_ptr, cwd_ptr, &plain_si, &pi);
        if (created == 0) {
            spawn_err = ::GetLastError();
        }
    }

    if (created == 0) {
        return std::unexpected(
            std::format("failed to spawn '{}': {}", spec.args[0], format_win32_error(spawn_err)));
    }

    HandleGuard proc(pi.hProcess);
    HandleGuard thread(pi.hThread);

    // Attach child to Job Object while suspended. Gracefully ignore ERROR_ACCESS_DENIED
    // (e.g. restricted nested-job container without breakaway privilege).
    if (job.valid()) {
        if (::AssignProcessToJobObject(job.handle, proc.handle) == 0) {
            const DWORD err = ::GetLastError();
            if (err == ERROR_ACCESS_DENIED) {
                job.close_now();
            } else {
                // Non-fatal fallback: release job rather than failing builds on exotic sandboxes.
                job.close_now();
            }
        }
    }

    if (spec.cpu_affinity.has_value()) {
        if (::SetProcessAffinityMask(proc.handle, affinity_mask) == 0) {
            const DWORD err = ::GetLastError();
            (void)::TerminateProcess(proc.handle, 1);
            return std::unexpected(std::format("SetProcessAffinityMask('{}') failed: {}",
                                               *spec.cpu_affinity, format_win32_error(err)));
        }
    }

    if (start_suspended) {
        if (::ResumeThread(thread.handle) == static_cast<DWORD>(-1)) {
            const DWORD err = ::GetLastError();
            (void)::TerminateProcess(proc.handle, 1);
            return std::unexpected(
                std::format("ResumeThread failed: {}", format_win32_error(err)));
        }
    }
    thread.close_now();

    std::string output;
    std::string stdout_output;
    std::string stderr_output;

    if (spec.capture_stderr_separately) {
        {
            std::jthread err_reader([&err_read, &stderr_output]() {
                drain_pipe_handle(err_read.handle, stderr_output);
            });
            drain_pipe_handle(out_read.handle, stdout_output);
        }
        out_read.close_now();
        err_read.close_now();

        output.reserve(stdout_output.size() + stderr_output.size());
        output.append(stdout_output);
        output.append(stderr_output);
    } else if (spec.capture_output) {
        drain_pipe_handle(out_read.handle, output);
        out_read.close_now();
    }

    const DWORD wait_rc = ::WaitForSingleObject(proc.handle, INFINITE);
    if (wait_rc != WAIT_OBJECT_0) {
        return std::unexpected(
            std::format("WaitForSingleObject failed: {}", format_win32_error(::GetLastError())));
    }

    DWORD raw_exit_code = 1;
    if (::GetExitCodeProcess(proc.handle, &raw_exit_code) == 0) {
        return std::unexpected(
            std::format("GetExitCodeProcess failed: {}", format_win32_error(::GetLastError())));
    }

    return ProcessResult{static_cast<int>(raw_exit_code), std::move(output),
                         std::move(stdout_output), std::move(stderr_output)};
}

} // namespace argo::process
