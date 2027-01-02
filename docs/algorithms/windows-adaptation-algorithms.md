# Argo Windows Adaptation Algorithms & Mechanisms (Phase 2 + Phase 3)

> **Stage 3 — Algorithm Document (*How*)**  
> **Upstream Gates**: Frozen Stage 1 Architecture ([windows-adaptation-architecture.md](../architecture/windows-adaptation-architecture.md)) and Stage 2 Specification ([windows-adaptation-spec.md](../specifications/windows-adaptation-spec.md)).  
> **Scope**: Concrete C++23 / Win32 data structures, exact quoting/handle/Job-Object/pipe protocols, overlapped `ReadDirectoryChangesW` debounce FSM, `LockFileEx` reentrancy & `.old` self-upgrade state machines, drive-letter-safe & MSVC JSON depfile parsers, quoted dotted TOML & `cfg(...)` recursive-descent evaluators, pure ISO C++23 POSIX `ustar` + RFC 1952 `.gz` binary writer, VS/SDK environment snapshot caching, UTF-8 `@rsp` spilling, MSVC/Clang/Clang-cl module pipelines, complexity bounds, and independent reference oracles.

---

## 1. Win32 Thread-Safe Subprocess Engine (`win32_process.cppm` — `argo.process.native`)

### 1.1 Data Structures & `<windows.h>` Quarantine
```cpp
module;
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

export module argo.process.native;
// ...
struct HandleGuard {
    HANDLE h = INVALID_HANDLE_VALUE;
    ~HandleGuard() noexcept {
        if (h != nullptr && h != INVALID_HANDLE_VALUE) {
            ::CloseHandle(h);
        }
    }
    // move-only
};

struct AttrListGuard {
    std::vector<std::byte> storage;
    LPPROC_THREAD_ATTRIBUTE_LIST list = nullptr;
    ~AttrListGuard() noexcept {
        if (list != nullptr) {
            ::DeleteProcThreadAttributeList(list);
        }
    }
};
```

### 1.2 Exact `CommandLineToArgvW` Quoting & UTF-8 <-> UTF-16 Conversion
- **UTF-8 -> UTF-16**: `MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, ...)` (rejecting invalid UTF-8 cleanly; empty input returns empty `std::wstring`).
- **UTF-16 -> UTF-8**: `WideCharToMultiByte(CP_UTF8, 0, ...)`.
- **`win32_quote_arg(arg)`** (exact inverse of Microsoft CRT / `CommandLineToArgvW` parsing rules):
  1. If `arg` is empty, return `L"\"\""`.
  2. If `arg` contains none of `' '`, `'\t'`, `'\n'`, `'\v'`, `'"'`, return `arg` unquoted.
  3. Otherwise emit opening `'"'` and scan characters maintaining `backslashes = 0`:
     - On `'\\'`: increment `backslashes`.
     - On `'"'`: emit `2 * backslashes + 1` backslashes, emit `'"'`, reset `backslashes = 0`.
     - On any other char `c`: emit `backslashes` backslashes, emit `c`, reset `backslashes = 0`.
  4. At end of argument: emit `2 * backslashes` backslashes, then closing `'"'`.
- **Complexity**: $O(|arg|)$ per argument; zero shell metacharacter interpretation (`CreateProcessW` launches executables directly without `cmd.exe`).

### 1.3 Thread-Safe Handle Inheritance (`PROC_THREAD_ATTRIBUTE_HANDLE_LIST`)
Under `argo.pool` (e.g., 16 parallel compile/test worker threads), plain `bInheritHandles = TRUE` leaks sibling threads' pipe write ends into unrelated children, causing pipe readers to block forever waiting for EOF.

Algorithm:
1. Create anonymous pipe(s) via `CreatePipe(&read_h, &write_h, nullptr, 0)` (all handles initially **non-inheritable**).
2. Mark *only* the child write handle(s) inheritable: `SetHandleInformation(write_h, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT)`.
3. Collect explicit `HANDLE inherit_list[2]` (1 handle when combining stdout+stderr, 2 distinct handles when `spec.capture_stderr_separately == true`).
4. Query size with `InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes)`, allocate `AttrListGuard`, call `InitializeProcThreadAttributeList(list, 1, 0, &bytes)`, and bind `UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit_list, count * sizeof(HANDLE), nullptr, nullptr)`.
5. Populate `STARTUPINFOEXW`: `StartupInfo.cb = sizeof(STARTUPINFOEXW)`, `StartupInfo.dwFlags = STARTF_USESTDHANDLES`, wire `hStdOutput`/`hStdError` (and `GetStdHandle(STD_INPUT_HANDLE)` or `NUL` handle for `hStdInput`), set `lpAttributeList = list`, and pass `EXTENDED_STARTUPINFO_PRESENT` with `bInheritHandles = TRUE` to `CreateProcessW` (guarded by a lightweight spawn-inherit synchronization lock so concurrent non-attribute spawns never race with temporary inheritable handles).
6. Immediately close parent copies of child write handles (`write_h`) right after `CreateProcessW` returns so EOF triggers deterministically when the child exits.

### 1.4 Deadlock-Free Concurrent Dual-Pipe Drain (>64 KiB Output)
- When `spec.capture_stderr_separately == true`:
  - Spawn one `std::jthread` draining `stderr_read` into `result.stderr_output` (4 KiB stack buffer loop calling `ReadFile` until `ERROR_BROKEN_PIPE` or `0` bytes read), while the calling thread simultaneously drains `stdout_read` into `result.stdout_output`.
  - Join the stderr reader thread before waiting for final exit code, and populate `result.output = result.stdout_output + result.stderr_output` for backward compatibility.
- When `spec.capture_output == true` (combined): single shared write pipe mapped to both `hStdOutput` and `hStdError`, drained synchronously on the calling thread.
- **Deadlock Freedom**: Both pipe buffers are continuously drained in parallel regardless of child write order or output volume (verified with >64 KiB / 256 KiB interleaved stdout+stderr stress tests).

### 1.5 Isolated `CREATE_UNICODE_ENVIRONMENT` Block Construction
Windows environment variable names are **case-insensitive** (`Path` vs `PATH`). Modifying parent `environ` is race-prone; instead:
1. If `spec.env_overrides.empty()`, pass `lpEnvironment = nullptr` (inherit parent environment with zero overhead).
2. Otherwise call `GetEnvironmentStringsW()` (guarded by RAII `FreeEnvironmentStringsW`), parse `KEY=VALUE` entries (preserving special Win32 drive-letter keys starting with `'='`, e.g., `=C:=...`) into a `std::map<std::wstring, std::wstring, AsciiCaseInsensitiveWLess>`.
3. Overlay each `(k, v)` from `spec.env_overrides` (converting UTF-8 -> UTF-16): inserting `L"PATH"` cleanly overwrites any existing `L"Path"`!
4. Serialize sorted `KEY=VALUE\0` entries followed by a terminating extra `\0` into `std::vector<wchar_t>` and pass `CREATE_UNICODE_ENVIRONMENT` to `CreateProcessW`.

### 1.6 Job Object Cleanup & `CREATE_SUSPENDED` CPU Affinity Pinning
1. Create an unnamed Job Object: `CreateJobObjectW(nullptr, nullptr)` and configure `JOBOBJECT_EXTENDED_LIMIT_INFORMATION` with `BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE`.
2. Pass `CREATE_SUSPENDED` in `dwCreationFlags` whenever Job Object attachment or `spec.cpu_affinity` is requested.
3. After `CreateProcessW` succeeds:
   - Call `AssignProcessToJobObject(job, pi.hProcess)`: if this fails with `ERROR_ACCESS_DENIED` (nested restricted job on older containers), close `job` and continue cleanly without failing the build.
   - If `spec.cpu_affinity.has_value()`: parse CPU indices via `parse_cpu_list(*spec.cpu_affinity)`, validate every index `< sizeof(DWORD_PTR) * 8`, build `DWORD_PTR mask = 0; for (int c : cpus) mask |= (DWORD_PTR{1} << c);`, and call `SetProcessAffinityMask(pi.hProcess, mask)`.
   - Call `ResumeThread(pi.hThread)`.
4. Drain pipe(s), call `WaitForSingleObject(pi.hProcess, INFINITE)`, read `GetExitCodeProcess(pi.hProcess, &code)`, and return `static_cast<int>(code)`. On destruction, `HandleGuard` closes `job`, atomically terminating any lingering grandchild processes.

---

## 2. Win32 Overlapped Recursive File Watcher (`win32_watch.cppm` — `argo.watch`)

### 2.1 Data Structures
```cpp
struct Win32WatchRoot {
    std::filesystem::path root_path;
    HandleGuard dir_handle;     // CreateFileW(..., FILE_LIST_DIRECTORY, SHARE_R|W|D, OPEN_EXISTING,
                                //                 FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED)
    HandleGuard io_event;       // CreateEventW(nullptr, TRUE, FALSE, nullptr) manual-reset
    OVERLAPPED overlapped = {};
    alignas(DWORD) std::array<std::byte, 65536> buffer = {};
    bool armed = false;
};
```
- `NativeFileWatcher` holds `std::vector<Win32WatchRoot> roots_`, a manual-reset `HandleGuard stop_event_` signaled by `request_stop()` (`SetEvent(stop_event_)`), and `WatchOptions opts_`.
- `watched_dir_count()` returns the count of active root watches (or non-ignored directories under watched roots, matching `WatchOptions` ignore semantics).

### 2.2 Overlapped `ReadDirectoryChangesW` + `WaitForMultipleObjects` Debounce FSM
```text
arm_read(root):
    ResetEvent(root.io_event)
    root.overlapped = {}; root.overlapped.hEvent = root.io_event
    ReadDirectoryChangesW(
        root.dir_handle, root.buffer.data(), 65536,
        /*bWatchSubtree=*/TRUE,
        FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME |
        FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE |
        FILE_NOTIFY_CHANGE_CREATION,
        nullptr, &root.overlapped, nullptr)
    root.armed = true

wait_for_batch():
    state = Idle; batch = {}; deadline = none
    idle_deadline = (opts.timeout_ms >= 0) ? now + opts.timeout_ms : none
    handles = [stop_event_, root[0].io_event, ..., root[k-1].io_event]
    loop:
        compute wait_ms:
            if state == Debouncing: wait_ms = max(0, ceil_ms(deadline - now))
            else if idle_deadline:  wait_ms = max(0, ceil_ms(idle_deadline - now))
            else:                   wait_ms = INFINITE
        rc = WaitForMultipleObjects(handles.size(), handles.data(), FALSE, wait_ms)
        if rc == WAIT_OBJECT_0:  // stop_event_
            return empty batch
        if rc == WAIT_TIMEOUT:
            return sorted deduplicated batch (non-empty if Debouncing, empty if idle timeout)
        if rc in [WAIT_OBJECT_0 + 1 .. WAIT_OBJECT_0 + k]:
            root = roots_[rc - (WAIT_OBJECT_0 + 1)]
            DWORD bytes = 0
            ok = GetOverlappedResult(root.dir_handle, &root.overlapped, &bytes, FALSE)
            root.armed = false
            if !ok && GetLastError() == ERROR_NOTIFY_ENUM_DIR:
                batch.insert(root.root_path)  // overflow -> synthetic root event
            else if ok && bytes > 0:
                walk FILE_NOTIFY_INFORMATION entries by NextEntryOffset:
                    rel = utf16_to_utf8(info->FileName, info->FileNameLength / sizeof(WCHAR))
                    if !is_ignored_path(rel, opts_):
                        full = root.root_path / rel
                        batch.insert(full)
                        state = Debouncing
                        deadline = steady_clock::now() + opts_.debounce_ms
            arm_read(root)
            if opts_.max_events > 0 && batch.size() >= opts_.max_events:
                return sorted deduplicated batch
```
- **Safe Destructor Teardown**: Before freeing `Win32WatchRoot::buffer`, the destructor calls `CancelIoEx(root.dir_handle, &root.overlapped)` and waits via `GetOverlappedResult(..., TRUE)` if `root.armed == true`, strictly preventing kernel write-after-free on asynchronous I/O buffers.
- **Idle CPU Cost**: Strictly `0%` (`WaitForMultipleObjects` blocks with `INFINITE` when idle).

---

## 3. Win32 Filesystem Locking, Self-Upgrade `.old` Dance, Console & Depfiles (`fs.cppm`, `ui.cppm`, `cas.cppm`)

### 3.1 Reentrant `TargetDirLock` (`CreateFileW` + `LockFileEx` / `UnlockFileEx`)
```cpp
struct Win32ActiveLock {
    HANDLE file_handle = INVALID_HANDLE_VALUE;
    std::thread::id owner_thread;
    std::size_t ref_count = 0;
};
```
1. Canonicalize `<target_dir>/.argo-lock` and lowercase ASCII characters to produce a case-insensitive lock key `norm_key` (preventing `C:\Proj` vs `c:\proj` double-locking on NTFS).
2. Under process-local `std::mutex`:
   - If `active_locks[norm_key]` exists and `owner_thread == std::this_thread::get_id()`: increment `ref_count` and return immediately (zero deadlock on nested workspace/test builds).
3. Open `<target_dir>/.argo-lock` via `CreateFileW(..., GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr)`.
4. Attempt non-blocking probe `LockFileEx(h, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &ov)`:
   - If `ERROR_LOCK_VIOLATION`, fall back to blocking `LockFileEx(h, LOCKFILE_EXCLUSIVE_LOCK, 0, 1, 0, &ov)` (outside the process mutex so unrelated lock keys stay concurrent).
5. On `unlock()`: decrement `ref_count`; when `0`, invoke `UnlockFileEx(h, 0, 1, 0, &ov)` + `CloseHandle(h)` and erase `norm_key`.

### 3.2 Bounded Transient Rename Retries & Running-`.exe` `.old` Self-Upgrade Dance
- **`rename_with_retry(src, dst)`** (used by `write_text_file_atomic`, `commit_file_if_changed`, and `git_source` on `_WIN32`):
  - Loops up to `kMaxAttempts = 6` calling `MoveFileExW(src, dst, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)`.
  - On `ERROR_SHARING_VIOLATION` or `ERROR_ACCESS_DENIED`, sleeps `10ms, 20ms, 40ms, 80ms, 80ms` (bounded ≤ 230 ms total) before retrying; immediately fails on permanent errors (`ERROR_PATH_NOT_FOUND`, `ERROR_INVALID_NAME`).
- **`install_executable(src, dst)` on Windows**:
  1. Best-effort delete any stale `<dst>.old` from an earlier self-upgrade.
  2. Copy `src` to sibling temp file `<dst>.tmp.<pid>.<seq>` in `dst.parent_path()`.
  3. Attempt `rename_with_retry(tmp, dst)`.
  4. If step 3 fails with `ERROR_ACCESS_DENIED` or `ERROR_SHARING_VIOLATION` (because `dst` is currently executing, e.g., `argo.exe` upgrading itself):
     - Move live `dst` -> `<dst>.old` via `MoveFileExW(dst, old, MOVEFILE_REPLACE_EXISTING)` (NTFS permits renaming a mapped executable!).
     - Move `tmp` -> `dst` via `rename_with_retry(tmp, dst)`.
     - Attempt best-effort `DeleteFileW(old)` (ignoring failure while the old image remains mapped; cleaned up on the next install).

### 3.3 Console UTF-8 & Virtual Terminal Init (`ui.cppm`)
- `is_stderr_tty()`: returns `_isatty(_fileno(stderr)) != 0` on `_WIN32`.
- `init_console()` (guarded by `std::call_once`):
  1. `SetConsoleOutputCP(CP_UTF8)` and `SetConsoleCP(CP_UTF8)` so UTF-8 box-drawing (`├──`, `└──`), diagnostics, and Unicode filenames render cleanly in PowerShell, Windows Terminal, and `cmd.exe`.
  2. Retrieve `HANDLE h = GetStdHandle(STD_ERROR_HANDLE)`; if `GetConsoleMode(h, &mode)` succeeds, call `SetConsoleMode(h, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING)` so Cargo-style ANSI escape sequences work natively.

### 3.4 Drive-Letter-Safe Makefile Depfile Lexer & MSVC JSON Depfile Parser (`cas.cppm`)
- **Windows `C:` Drive-Letter Fix in `find_unescaped_colon(sv)`**:
  ```text
  for i in 0 .. sv.size() - 1:
      if sv[i] == ':' && !is_escaped(sv, i):
          // Guard Windows drive prefix `[A-Za-z]:[/\\]` at token start:
          bool at_token_start = (i == 1) || (i >= 2 && is_unescaped_ws(sv[i - 2]))
          bool is_drive_letter = (i >= 1) && at_token_start
              && is_ascii_alpha(sv[i - 1])
              && (i + 1 < sv.size()) && (sv[i + 1] == '\\' || sv[i + 1] == '/')
          if is_drive_letter:
              continue
          return i
  ```
  Example: `C:\build\foo.obj: C:\proj\include\bar.h C:\inc\baz.hpp` skips `C:` at index 1 and splits cleanly at index 16!
- **`parse_msvc_depfile_json(json_text)`**:
  1. Strips any leading UTF-8 BOM (`0xEF 0xBB 0xBF`) and parses `json_text` via `argo::json::parse_json`.
  2. Navigates root object -> `"Data"` object -> `"Includes"` string array (tolerating optional empty array when a pure C++23 module includes zero headers).
  3. Normalizes each path string, deduplicates while preserving deterministic sorted order, and returns `std::vector<std::filesystem::path>`.
- **`is_bmi_role(role)`**: returns `true` for `"bmi"`, `"pcm"`, `"gcm"`, and `"ifc"`, ensuring restored MSVC `.ifc` files commit through `commit_file_if_changed` (preserving Early-Cutoff mtime stability!).

---

## 4. Quoted Dotted TOML Headers & `cfg(...)` Recursive-Descent Evaluator (`argo-toml`)

### 4.1 Quoted Dotted Header Lexing & Comment-Preserving `Editor` (`toml.cppm`)
- **Header Segment Parser**: Given `[ ... ]` (outside strings and comments):
  - Repeatedly parse one key segment:
    - Bare key (`[A-Za-z0-9_-]+`)
    - Single-quoted literal key (`'...'`, no escape processing, dots inside quotes are literal!)
    - Double-quoted basic key (`"..."`, full TOML string escapes, dots inside quotes are literal!)
  - Expect `.` between segments until closing `]`.
  - Example: `[target.'cfg(all(unix, clang))'.profile.dev]` yields `["target", "cfg(all(unix, clang))", "profile", "dev"]`.
- **Table Lookup & `Editor` Preservation**:
  - `Document::root` stores the exact nested `Table` chain (`root["target"]["cfg(all(unix, clang))"]["profile"]["dev"]`).
  - `Editor` indexes each `[header]` line by its canonical parsed segment list (e.g., canonical quoted key string) rather than naive `.`-splitting, guaranteeing `Editor::set_entry("dependencies", ...)` never collides with or rewrites `[target.'cfg(windows)'.dependencies]`.

### 4.2 `cfg(...)` AST, Recursive-Descent Parser & Active-Target Merge (`manifest.cppm`)
```cpp
struct CfgExpr {
    enum class Kind { Bare, KeyVal, All, Any, Not };
    Kind kind;
    std::string key;                 // bare ident OR kv key ("target_os", "target_arch", "target_family", "compiler")
    std::string value;               // kv string literal
    std::vector<CfgExpr> children;   // populated for All / Any / Not
};
```
- **Parser Algorithm (`parse_cfg_expr`)**:
  - Single-pass cursor with `depth <= 32` guard (preventing stack overflow on adversarial nesting).
  - Requires outer wrapper `cfg(` ... `)` with zero trailing non-whitespace tokens.
  - Validates every leaf predicate immediately against the frozen predicate table (`windows`, `unix`, `linux`, `macos`, `msvc`, `clang`, `clang-cl`, `gcc`, `x86_64`, `aarch64`; keys `target_os`, `target_arch`, `target_family`, `compiler` with valid enum values).
- **Evaluation Algorithm (`eval_cfg_expr(node, ctx)`)**:
  - Pure $O(|AST|)$ recursive evaluation against `TargetContext{os, arch, compiler}`.
- **Deterministic Merge (`apply_target_overrides(manifest, ctx)`)**:
  - Iterates `manifest.target_overrides` in declaration order; for each override where `eval_cfg_expr(ov.cfg, ctx) == true`:
    - Appends vector fields (`build.flags`, `build.exclude`, `build.links`, `profile.flags`, etc.).
    - Overlays explicitly present `std::optional` scalar fields (`opt_level`, `debug`, `lto`, `crt`).
    - Merges `dependencies`, `dev_dependencies`, `build_dependencies` (replacing existing entry with same `name` or appending new entry) and `lints.cxx` (`insert_or_assign`).
  - Clears `target_overrides` on the resolved copy so downstream code never double-applies overrides.

---

## 5. Pure ISO C++23 Deterministic POSIX `ustar` + RFC 1952 `.gz` Writer & Path Guard (`argo-resolver`)

### 5.1 POSIX `ustar` 512-Byte Block Writer
Given sorted relative POSIX paths `[(rel_path, file_bytes)]` prefixed with `<name>-<ver>/`:
1. **Path Split (`<= 255` bytes)**:
   - If `entry_path.size() <= 100`: `name = entry_path`, `prefix = ""`.
   - Else search for the rightmost `'/'` at index `s <= 155` such that `entry_path.size() - s - 1 <= 100`: set `prefix = entry_path[0..s)`, `name = entry_path[s+1..]`. Reject paths that cannot be split cleanly.
2. **512-Byte Zero-Initialized Header Layout**:
   ```text
   Offset  Size  Field      Deterministic Value
   0       100   name       NUL-padded entry name
   100     8     mode       "0000644\0"
   108     8     uid        "0000000\0"
   116     8     gid        "0000000\0"
   124     12    size       11-digit zero-padded octal file size + '\0'
   136     12    mtime      "00000000000\0" (epoch 0 for cross-OS determinism)
   148     8     chksum     Initially 8 ASCII spaces (0x20) during sum computation
   156     1     typeflag   '0' (regular file)
   257     6     magic      "ustar\0"
   263     2     version    "00"
   265     32    uname      all '\0'
   297     32    gname      all '\0'
   345     155   prefix     NUL-padded path prefix (empty if len <= 100)
   ```
3. **Header Checksum**: Compute `uint32_t sum = sum of all 512 bytes as unsigned uint8_t` (with bytes `148..155` equal to `0x20`), then write `std::format("{:06o}\0 ", sum)` into bytes `148..155`.
4. **Payload & EOF**: Emit raw file bytes padded with `0x00` to the next 512-byte boundary. After all files, emit two 512-byte all-zero EOF blocks (`1024` zero bytes).

### 5.2 RFC 1952 GZIP Stream + RFC 1951 Stored-Block DEFLATE + IEEE CRC-32
1. **10-Byte Deterministic GZIP Header**:
   `{ 0x1F, 0x8B, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF }`
   (`ID1=0x1f`, `ID2=0x8b`, `CM=8` DEFLATE, `FLG=0`, `MTIME=0`, `XFL=0`, `OS=255` unknown — guarantees identical bytes on Windows, Linux, and macOS!).
2. **RFC 1951 Stored-Block Payload (`BTYPE = 00`)**:
   - Split raw `.tar` bytes into chunks of at most `65,535` (`0xFFFF`) bytes (emitting one 0-byte final block if input is empty).
   - For each chunk of length `len` (`uint16_t`), with `nlen = static_cast<uint16_t>(~len)`:
     - Emit 1 byte: `is_last ? 0x01 : 0x00` (`BFINAL` in bit 0, `BTYPE=00` in bits 1–2).
     - Emit `len` (2 bytes little-endian) and `nlen` (2 bytes little-endian).
     - Emit the `len` raw bytes verbatim.
3. **IEEE 802.3 CRC-32 & `ISIZE` Trailer (8 Bytes)**:
   - Precompute 256-entry `constexpr` CRC-32 table with reversed polynomial `0xEDB88320u`.
   - Update CRC-32 across all raw `.tar` bytes (`crc = ~0u; for b: crc = table[(crc ^ b) & 0xFF] ^ (crc >> 8); crc = ~crc;`).
   - Emit `crc` (4 bytes little-endian) followed by `static_cast<uint32_t>(tar_bytes.size() & 0xFFFFFFFFULL)` (4 bytes little-endian).
- **Complexity**: $O(N)$ time, single pass over raw bytes, zero external processes.
- **Reference Oracle**:
  - CRC-32 unit-tested against standard vector `"123456789"` -> `0xCBF43926`.
  - Packed `.tar.gz` verified for round-trip extraction with both Windows `bsdtar` (`tar.exe -xzf`) and Linux GNU `tar -xzf`, plus SHA-256 byte-equality across distinct timestamps.

### 5.3 Drive-Letter Path-Traversal Guard & `file://` URL Normalization
- **`contains_unsafe_path_segment(entry)`**:
  1. Reject empty, embedded `'\0'`, leading `'/'`, or leading `'\\'`.
  2. Reject Windows drive-letter prefix: `entry.size() >= 2 && is_ascii_alpha(entry[0]) && entry[1] == ':'` (blocks `C:foo`, `C:\foo`, `a:/bar`).
  3. Split on both `'/'` and `'\\'`: reject any segment equal to `".."` or containing `':'` (blocks NTFS alternate data streams `file:stream` and nested drive prefixes).
- **`file_url_to_path(url)`**:
  - Strip `"file://"` prefix.
  - If remaining starts with `'/'` followed by `[A-Za-z]:` (e.g., `/C:/work/index`), strip the leading `'/'` -> `C:/work/index`.
  - Else if remaining starts directly with `[A-Za-z]:` (e.g., `C:/work/index`), keep as-is.
  - Else preserve leading `'/'` for Unix absolute paths (`file:///tmp/index` -> `/tmp/index`).

---

## 6. VS/MSVC/SDK Discovery, Snapshot Cache, `@rsp` Spilling & Windows Toolchain Pipelines (`argo-compiler`)

### 6.1 Shared VS/MSVC/SDK Discovery & Cached Snapshot (`msvc_env.cppm`)
```text
discover_msvc_env(runner, cache_root):
  1. Fast Path (Active Dev Shell):
     If env has `VSCMD_VER` OR (`VCINSTALLDIR` && `INCLUDE` && `LIB`):
       Locate `cl.exe`, `link.exe`, `lib.exe` on `PATH` and `std.ixx` under
       `%VCToolsInstallDir%\modules\std.ixx` -> return immediately (0 subprocesses!).
  2. Discovery via `vswhere.exe`:
     Probe `%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe`
     Run: `vswhere.exe -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -format json`
     Extract `installationPath`; find latest toolset dir under `<install>\VC\Tools\MSVC\*`
     Verify `<toolset>\modules\std.ixx` and `<toolset>\bin\Hostx64\x64\cl.exe`.
  3. Snapshot Cache Lookup:
     cl_meta = file_meta(cl_exe)
     cache_key = sha256_hex(install_path + "|" + toolset_ver + "|x64|" + cl_meta.mtime + "|" + cl_meta.size).substr(0, 16)
     cache_file = <cache_root>/msvc-env/<cache_key>.json
     If cache_file exists and parses cleanly:
       Return cached MsvcEnvInfo (< 1 ms, 0 bat invocations!).
  4. One-Shot Batch Capture (Cold Cache Only):
     Locate `<install>\VC\Auxiliary\Build\vcvarsall.bat` (fallback `<install>\Common7\Tools\VsDevCmd.bat`).
     Run via NativeProcessRunner:
       `cmd.exe /d /s /c ""vcvarsall.bat" amd64 >NUL 2>&1 && set"`
     Parse `KEY=VALUE` stdout lines, retaining `PATH`, `INCLUDE`, `LIB`, `LIBPATH`,
     `VCToolsInstallDir`, `VCINSTALLDIR`, `WindowsSdkDir`, `WindowsSDKVersion`, `UCRTVersion`.
     Persist atomically to `cache_file` via `write_text_file_atomic`.
     Return MsvcEnvInfo.
```
- **Zero Global Mutation**: Captured variables are passed via `CommandSpec::env_overrides` to compiler/linker/archiver/scanner invocations, keeping Argo thread-safe and test-isolated.

### 6.2 Automatic UTF-8 Response File (`@rsp`) Spilling
Windows `CreateProcessW` enforces a `32,767`-character command-line limit (easily exceeded by large workspaces with many `/reference`, `/I`, and `.obj` paths).
1. Estimate total quoted command line length: `len = sum(win32_quote_arg(a).size() + 1)`.
2. If `len <= 24000` (safe margin below 32 KiB): pass `args` directly with zero extra file I/O.
3. If `len > 24000`:
   - Format `args[1..]` one quoted token per line (using Windows double-quote escaping rules for spaces/backslashes) into UTF-8 text.
   - Write atomically to unique sibling temp file `<target_hint>.rsp.tmp.<pid>.<seq>` wrapped in RAII `TempFileGuard`.
   - Execute `[args[0], "@" + rsp_path.string()]`.

### 6.3 Side-by-Side Windows Toolchain Pipelines

| Step | `MsvcToolchain` (`cl.exe`) | Windows `ClangToolchain` (`clang++.exe`) | `ClangClToolchain` (`clang-cl.exe`) |
| :--- | :--- | :--- | :--- |
| **`std` BMI** | `cl /nologo /c /interface /TP <std.ixx> /ifcOutput <std>.ifc.tmp /Fo<std>.obj /std:c++23preview` (or `/std:c++latest`) + CRT | `clang++ -std=c++23 -x c++-module --precompile <std.ixx> -o <std>.pcm.tmp` + `-c <std>.pcm -o <std>.obj` (no `-stdlib=libc++`, no `-fPIC`) | `clang-cl /nologo /c /std:c++23preview /clang:-x /clang:c++-module /clang:-fmodule-output=<std>.pcm.tmp /Fo<std>.obj <std.ixx>` + CRT |
| **User `.cppm` (Early-Cutoff)** | `cl /nologo /c /interface /TP <src> /ifcOutput <m>.ifc.tmp /Fo<obj> [/reference D=P.ifc ...] /sourceDependencies <dep.json>` -> `commit_file_if_changed(.ifc.tmp, .ifc)` | `clang++ -std=c++23 -x c++-module -fmodule-output=<m>.pcm.tmp -c <src> -o <obj> [-fmodule-file=D=P.pcm ...] -MMD -MF <dep.d>` -> `commit_file_if_changed(.pcm.tmp, .pcm)` | `clang-cl /nologo /c /clang:-x /clang:c++-module /clang:-fmodule-output=<m>.pcm.tmp /Fo<obj> [/clang:-fmodule-file=D=P.pcm ...] /clang:-MMD /clang:-MF /clang:<dep.d> <src>` -> `commit_file_if_changed(.pcm.tmp, .pcm)` |
| **Module Scan (P1689R5)** | `cl /nologo /scanDependencies <out.json> /TP /c /FoNUL ... <src>` -> `parse_p1689_json` | `clang-scan-deps -format=p1689 -- clang++ -std=c++23 ... -x c++-module <src> -c -o NUL` | `clang-scan-deps -format=p1689 -- clang-cl ... /clang:-x /clang:c++-module <src> /c /FoNUL` |
| **Static Archive** | `lib.exe /nologo /OUT:<name>.lib <objs...>` | `llvm-lib.exe /nologo /OUT:<name>.lib <objs...>` (fallback `lib.exe`) | `llvm-lib.exe /nologo /OUT:<name>.lib <objs...>` (fallback `lib.exe`) |
| **Exe / `cdylib` Link** | `link.exe /nologo [/DLL /IMPLIB:<n>.lib] /OUT:<out> <objs...> <libs...>` | `clang++ -fuse-ld=lld [-shared -Wl,/IMPLIB:<n>.lib] -o <out> <objs...> <libs...>` (no `-Wl,-soname`) | `lld-link.exe /nologo [/DLL /IMPLIB:<n>.lib] /OUT:<out> <objs...> <libs...>` |

- **`/std:c++23preview` Probe (Cached Once per `cl.exe`)**:
  - Invokes `cl.exe /nologo /std:c++23preview /Zs /TP NUL` (or empty temp `.cpp` if `NUL` is rejected by a toolset) once per `cl.exe` path and caches boolean support in a mutex-guarded in-process map; uses `/std:c++23preview` when exit code is `0` and output lacks `D9002` ("ignoring unknown option"), otherwise falls back to `/std:c++latest`.

### 6.4 `compdb` MSVC `clangd` Sanitization Algorithm (`compdb.cppm`)
```text
sanitize_msvc_args_for_clangd(args):
  out = []
  i = 0
  while i < args.size():
    a = args[i]
    // Normalize leading '-' or '/' switch prefix for MSVC driver options:
    norm = (a.size() >= 2 && (a[0] == '/' || a[0] == '-')) ? ("/" + a.substr(1)) : a
    // Standalone MSVC BMI flags (no trailing argument):
    if norm in {"/interface", "/internalPartition", "/ifcOnly"}:
      i += 1; continue
    // Attached-value MSVC BMI / depfile flags:
    if norm starts_with any {"/ifcOutput:", "/reference:", "/ifcSearchDir:", "/sourceDependencies:"}:
      i += 1; continue
    // Two-token MSVC BMI / depfile flags (skip flag + following argument):
    if norm in {"/ifcOutput", "/reference", "/ifcSearchDir", "/sourceDependencies"}:
      i += 2; continue
    out.push_back(a)
    i += 1
  return out
```
- **Invariant**: Preserves `cl.exe` driver path, `/std:*`, `/I`, `/external:I`, `/D`, `/EHsc`, `/utf-8`, warning flags, and source path while stripping only `.ifc`-specific flags that `clangd` cannot interpret.

---

## 7. CMake 4.1+ UUID Dispatch, `PATH` DLL Injection & Windows Bridge Tokenizers

### 7.1 CMake 4.1+ `CMAKE_EXPERIMENTAL_CXX_IMPORT_STD` Auto-Selection
Before `project()`:
```cmake
if(NOT DEFINED CMAKE_EXPERIMENTAL_CXX_IMPORT_STD)
    if(CMAKE_VERSION VERSION_LESS "4.3")
        # Verified experimental gate UUID for CMake 4.1.x (VS 18 ships 4.1.1-msvc1) and 4.2.x
        set(CMAKE_EXPERIMENTAL_CXX_IMPORT_STD "d0edc3af-4c50-42ea-a356-e2862fe7a444")
    else()
        # Experimental gate UUID for CMake 4.3+
        set(CMAKE_EXPERIMENTAL_CXX_IMPORT_STD "451f2fe2-a8a2-47c3-bc32-94786d8fc91b")
    endif()
endif()
```
- Checking `if(NOT DEFINED ...)` lets developers or CI override via `-DCMAKE_EXPERIMENTAL_CXX_IMPORT_STD=<uuid>` if a future CMake minor release rotates the experimental gate UUID, while keeping zero-config bootstrap working seamlessly across VS 18's CMake `4.1.1-msvc1`, CMake `4.2.x`, and CMake `4.3+`.
- **Windows Clang + MSVC STL `std.ixx` Fallback**: Because CMake 4.1's `Clang-CXX-CXXImportStd.cmake` rejects MSVC STL `modules.json` (supporting only `libc++` and `libstdc++`), when `WIN32 AND CMAKE_CXX_COMPILER_ID STREQUAL "Clang"` and `"23"` is not in `CMAKE_CXX_COMPILER_IMPORT_STD`, `CMakeLists.txt` clears `CMAKE_CXX_MODULE_STD` after `project()`, locates `%VCToolsInstallDir%\modules\std.ixx`, builds a dedicated `STATIC` C++23 module target (`-std=c++23 -x c++-module -Wno-reserved-module-identifier -Wno-include-angled-in-module-purview`), and links it transitively via `argo_options`. Similarly, MSVC `/...` flags are gated on `CMAKE_CXX_COMPILER_ID STREQUAL "MSVC" OR CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC"` (not `if(MSVC)`, which is true for GNU-driver `clang++` on Windows).

### 7.2 Windows `PATH` (`;`) DLL Injection & `PATHEXT` Plugin Lookup
- **Runtime DLL Injection**:
  - Collect unique directories containing built `.dll` targets (`<profile_dir>`, `<profile_dir>\deps`, plus explicit `link_dirs`).
  - Read current `PATH` (case-insensitively on Windows), prepend deduplicated DLL directories joined by `';'`, and pass via `CommandSpec::env_overrides["PATH"]`.
- **External Plugin Discovery (`argo-<cmd>`)**:
  - Split `PATH` on `';'`.
  - Read `PATHEXT` (defaulting to `".COM;.EXE;.BAT;.CMD"`), split on `';'`, normalize to lowercase, prioritizing `.exe`.
  - For each directory `d` in `PATH` and extension `ext` in `PATHEXT`: check regular file `d / ("argo-" + cmd + ext)`; return first match.

### 7.3 Windows-Safe `pkg-config` & `xrepo` Tokenizers
- POSIX tokenizers treat any unquoted `\` as an escape character, which corrupts Windows paths like `-IC:\libs\include` into `-IC:libsinclude`.
- **Windows-Aware Unquoted Escape Rule**:
  - Treat `\` followed by whitespace (`' '`, `'\t'`) or quote (`'"'`, `'\''`) as an escape sequence (`\ ` -> `' '`).
  - Preserve `\` followed by any other character (path separator in `C:\vcpkg\installed\include` or `..\lib\foo.lib`) verbatim!
- **Flag Classification**:
  - Recognize `/I<dir>` and `/I <dir>` -> `include_dirs`, `/D<def>` -> `defines`, `/LIBPATH:<dir>` -> `link_dirs`, and bare `*.lib` paths -> `links` (alongside existing `-I`/`-D`/`-L`/`-l`/`*.a`/`*.so` handling).

---

## 8. Stage 3 Exit Gate Checklist

- [x] Win32 `CreateProcessW` quoting, `PROC_THREAD_ATTRIBUTE_HANDLE_LIST`, deadlock-free dual-pipe reader threads, case-insensitive `CREATE_UNICODE_ENVIRONMENT`, Job Object cleanup, and `CREATE_SUSPENDED` CPU affinity fully specified.
- [x] Win32 overlapped `ReadDirectoryChangesW` + `WaitForMultipleObjects` debounce FSM and UAF-safe `CancelIoEx` teardown fully specified.
- [x] Reentrant `LockFileEx`, bounded transient rename retry, running-`.exe` `.old` self-upgrade dance, console UTF-8/VT init, drive-letter-safe Makefile depfile lexer, and MSVC `/sourceDependencies` JSON parser fully specified.
- [x] Quoted dotted TOML header parsing, `Editor` preservation, `cfg(...)` recursive-descent AST & deterministic active-target merge fully specified.
- [x] Pure ISO C++23 POSIX `ustar` + RFC 1952 `.gz` (stored-block DEFLATE + IEEE CRC-32) binary layout, reference oracles, drive-letter traversal guard, and `file:///C:/...` normalization fully specified.
- [x] Shared VS/MSVC/SDK snapshot cache, UTF-8 `@rsp` spilling, MSVC / Windows Clang / Clang-cl module pipelines, `/std:c++23preview` probe, and `compdb` `clangd` sanitization filter fully specified.
- [x] CMake 4.1+ UUID guard, `PATH` DLL injection, `PATHEXT` plugin lookup, and Windows-safe `pkg-config`/`xrepo` tokenizers fully specified.
