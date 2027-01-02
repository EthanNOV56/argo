# Argo Windows Adaptation Architecture (Phase 2 + Phase 3)

> **Stage 1 — Architecture Document (*Where & Why*)**  
> **Baseline**: Completed 8-crate pure virtual workspace (`crates/argo-core`, `crates/argo-semver`, `crates/argo-toml`, `crates/argo-compiler`, `crates/argo-resolver`, `crates/argo-build`, `crates/argo-tools`, `crates/argo-cli`) with layered CMake DAG, 35 CLI subcommands, and 57 test suites.  
> **Scope**: Unified Phase 2 (Windows OS portability layer + Clang/LLVM targeting the MSVC ABI) and Phase 3 (Native MSVC `cl.exe`/`link.exe`/`lib.exe` toolchain) adaptation — crate/module boundaries, `<windows.h>` isolation, Windows directory & trust/failure domains, Architectural Decision Records (**ADR-016** through **ADR-023**), phased delivery tracks, and Definition of Done.  
> **Out of Scope**: Exact CLI flags, `Argo.toml` / `cfg(...)` / lint / CRT / cache schemas, public C++23 module API signatures, and acceptance matrices (deferred to **Stage 2 — Specification**); concrete Win32 handle/pipe/Job-Object/watcher state machines, pure C++23 `ustar` + RFC 1952 `.gz` writers, `cfg(...)` AST evaluation, VS environment snapshot caching, `@rsp` spilling, and MSVC JSON depfile lexers (deferred to **Stage 3 — Algorithm**).

---

## 1. Architectural Vision, Scope & Design Invariants

Argo expands from a Linux/macOS-primary C++23 build system to a first-class native **Windows (`x86_64` / `aarch64`)** build system and package manager delivering both Roadmap Phase 2 and Phase 3 together as one coherent platform release:

- **Windows OS Portability Layer**: Native Win32 process execution, recursive directory watching, advisory target-directory locking, running-executable self-upgrade, UTF-8 / Virtual Terminal console support, and Windows-safe depfiles inside `crates/argo-core`.
- **Three First-Class Windows Compiler Backends**:
  1. **Native MSVC (`msvc`)**: `cl.exe` / `link.exe` / `lib.exe` with MSVC STL `std.ixx`, `.ifc` BMIs, `/scanDependencies` P1689R5 scanning, and `/sourceDependencies` JSON header tracking.
  2. **Clang/LLVM GNU Driver (`clang`)**: `clang++.exe` targeting the MSVC ABI with MSVC STL `std.ixx`, `.pcm` BMIs, `lld-link`, and `llvm-lib`.
  3. **Clang/LLVM MSVC-Flag Driver (`clang-cl`)**: `clang-cl.exe` thin MSVC-flag frontend paired with Clang's `.pcm` C++23 module pipeline and `lld-link` / `llvm-lib`.
  - **Windows Default Toolchain Priority**: `msvc` -> `clang` -> `clang-cl` (preserving Linux/macOS default `clang` -> `gcc`).
- **Ecosystem Bridge Scope**: Keep existing `pkg-config` and `xrepo` bridges working cleanly on Windows (path separators, `.lib` libraries, MSVC flags); defer first-class `vcpkg` manifest/triplet integration to a dedicated follow-up milestone so core Windows stability and native C++23 modules land cleanly first.
- **Definition of Done (DoD)**:
  1. Clean local Windows CMake build (`CMake 4.1+` + Ninja) with both MSVC and Clang.
  2. All applicable CTest suites (57 migrated test targets) passing on Windows (MSVC and Clang) with zero Linux/macOS regressions.
  3. Native Windows self-hosting (`argo build --release` compiling Argo's own 8-crate workspace).
  4. Automated GitHub Actions `windows-latest` CI running MSVC build/tests, Clang build/tests, and self-hosting alongside existing Linux CI jobs.

All Windows adaptation work enforces five non-negotiable architectural invariants:

1. **Zero Third-Party C++ Core Dependencies Preserved**: Argo compiles purely with ISO C++23 (`import std;`) plus minimal OS Global Module Fragments (`module;`). Eliminating external GNU `tar`/`gzip` for registry packaging via a pure ISO C++23 `ustar` + RFC 1952 `.gz` writer actually *reduces* host tool dependencies across all platforms.
2. **Strict `<windows.h>` Quarantine Inside `crates/argo-core`**: Win32 headers and macros (`WIN32_LEAN_AND_MEAN`, `NOMINMAX`, `ERROR`, `DELETE`, `min`/`max`, `interface`) NEVER leak into `crates/argo-toml`, `crates/argo-semver`, `crates/argo-resolver`, `crates/argo-compiler`, `crates/argo-build`, `crates/argo-tools`, or `crates/argo-cli`.
3. **Strict Acyclic 8-Crate Topology & Single Subprocess Boundary**: All platform-specific subprocess, filesystem-watch, locking, and console primitives stay inside `crates/argo-core`. No upper crate calls Win32 APIs, `std::system`, or `popen` directly.
4. **Active-Target Cross-Platform Manifest Semantics**: Conditional `[target.'cfg(...)']` blocks are stored unevaluated in `Manifest` and evaluated for the active `(os, arch, compiler)` context before dependency resolution (`PubGrub`) and `Argo.lock` reconciliation, enabling a single `Argo.toml` (including Argo's own workspace!) to build seamlessly across Windows, Linux, and macOS.
5. **Zero Regression on Linux & macOS**: Existing POSIX pipelines, `< 5ms` no-op scans, Early-Cutoff BMI restat, ASan+UBSan/TSan presets, and deterministic self-hosting remain untouched.

---

## 2. Extended 8-Crate Workspace Topology & Platform Isolation Boundary

The 8-crate pure virtual workspace DAG remains strictly acyclic. Platform divergence is absorbed cleanly inside single-owner crates—most critically via **physically split OS implementation files** in `crates/argo-core` exporting unified module interfaces, and **shared VS/MSVC/SDK discovery** plus **polymorphic `Toolchain` backends** in `crates/argo-compiler`:

```mermaid
flowchart TD
    CLI["crates/argo-cli<br/>scaffold (cross-platform cfg), completions (+powershell),<br/>cli (msvc/clang-cl, PATH/;/.exe plugins), main.cpp (UTF-8 init)"]
    TOOLS["crates/argo-tools<br/>irim (Win ASan subset), bloat (PE .rdata),<br/>doc (--open Win), doctor & ide (VS/MSVC/LLVM probes)"]
    BUILD["crates/argo-build<br/>plan/engine/ops/test_runner (Toolchain naming, PATH DLLs, CRT check),<br/>cc_helper (MSVC/Clang/CMake --config), pkg_config & xrepo (Win), fuzz (MSVC err)"]
    COMP["crates/argo-compiler<br/>toolchain (extended API + Win Clang + @rsp), msvc_env (VS/SDK cache),<br/>msvc_toolchain, clang_cl_toolchain, scan_deps (cl /scanDependencies), compdb"]
    RES["crates/argo-resolver<br/>registry (pure C++23 ustar+.gz, bsdtar, drive-letter guard, file://),<br/>sparse_registry (file://, curl.exe), git_source (LOCALAPPDATA, rename retry)"]
    SEM["crates/argo-semver<br/>pure ISO C++23 SemVer 2.0 & VersionSet (platform-agnostic)"]
    TOML["crates/argo-toml<br/>toml (quoted dotted headers + Editor), manifest (cfg(), target overrides,<br/>crt, cross-backend lints), global_config (msvc/clang-cl, USERPROFILE)"]
    CORE["crates/argo-core<br/>argo.process.native: posix_process.cppm | win32_process.cppm<br/>argo.watch: posix_watch.cppm | win32_watch.cppm<br/>fs (LockFileEx, .old dance), ui (VT+UTF-8), cas (C: fix, ifc, MSVC JSON)"]

    CLI --> TOOLS
    TOOLS --> BUILD
    BUILD --> COMP
    BUILD --> RES
    COMP --> CORE
    RES --> SEM
    RES --> TOML
    RES --> CORE
    TOML --> CORE
    TOML --> SEM
```

### Physical Platform-File Split in `crates/argo-core`
Rather than intertwining `<unistd.h>`/`<sys/inotify.h>` and `<windows.h>` inside `#ifdef` monoliths, `crates/argo-core` splits its two OS-heavy subsystems into sibling files exporting identical module names and primary classes:

| Logical C++23 Module | Primary Exported Type | POSIX Implementation | Win32 Implementation |
| :--- | :--- | :--- | :--- |
| **`argo.process.native`** | `argo::process::NativeProcessRunner` | `crates/argo-core/src/posix_process.cppm` | `crates/argo-core/src/win32_process.cppm` |
| **`argo.watch`** | `argo::watch::NativeFileWatcher` | `crates/argo-core/src/posix_watch.cppm` | `crates/argo-core/src/win32_watch.cppm` |

Selection occurs cleanly at the build-graph boundary in both build systems:
- **CMake Bootstrap (`CMakeLists.txt`)**: `if(WIN32)` selects `win32_process.cppm` and `win32_watch.cppm`; `else()` selects `posix_process.cppm` and `posix_watch.cppm`.
- **Argo Self-Hosting (`crates/argo-core/Argo.toml`)**: Declarative target-gated exclusions:
  - `[target.'cfg(windows)'.build]` excludes `posix_process.cppm` and `posix_watch.cppm`.
  - `[target.'cfg(unix)'.build]` excludes `win32_process.cppm` and `win32_watch.cppm`.

This guarantees that every consumer (`argo-compiler`, `argo-resolver`, `argo-build`, `argo-tools`, `argo-cli`, and tests) imports `argo.process.native` and `argo.watch` uniformly with zero platform `#ifdef`s in upper crates.

---

## 3. Single-Owner Crate & Subsystem Placement

| Subsystem / Layer | Owning Crate & Files | Single Owner Of | Explicitly NOT Responsible For |
| :--- | :--- | :--- | :--- |
| **Win32 Subprocess Execution** | `crates/argo-core` (`win32_process.cppm`, `process.cppm`) | `CreateProcessW`, Windows argv quoting, `PROC_THREAD_ATTRIBUTE_HANDLE_LIST`, deadlock-free dual-pipe reader threads, isolated `CREATE_UNICODE_ENVIRONMENT`, Job Object process-tree cleanup, `CREATE_SUSPENDED` + `SetProcessAffinityMask` CPU pinning. | Compiler discovery, response-file formatting, `PATH` DLL layout decisions, or VS Dev Env probing. |
| **Win32 Directory Watcher** | `crates/argo-core` (`win32_watch.cppm`) | Overlapped `ReadDirectoryChangesW` recursive watch, `CreateEventW` stop signaling, `WaitForMultipleObjects` wait loop, ignore globs, and event debouncing behind `NativeFileWatcher`. | Re-running build commands or workspace discovery. |
| **Win32 FS, Console & Depfiles** | `crates/argo-core` (`fs.cppm`, `ui.cppm`, `cas.cppm`) | `CreateFileW` + `LockFileEx`/`UnlockFileEx` reentrant target locking, running-`.exe` `.old` self-upgrade dance, bounded transient rename retries, `_isatty` + `ENABLE_VIRTUAL_TERMINAL_PROCESSING` + `SetConsoleOutputCP(CP_UTF8)`, drive-letter-safe Makefile depfile parsing, `"ifc"` BMI role, and MSVC `/sourceDependencies` JSON depfile parsing. | Knowing MSVC compiler flags, manifest schemas, or directory conventions above `fs`. |
| **Cross-Platform Manifests & Global Config** | `crates/argo-toml` (`toml.cppm`, `manifest.cppm`, `global_config.cppm`) | Quoted dotted TOML table headers `[target.'cfg(...)'.<section>]` + comment-preserving `Editor` safety; `cfg(...)` predicate parsing & evaluation; deferred `TargetOverride` resolution; `[profile.*].crt`; cross-backend `[lints.cxx]` translation; `msvc`/`clang-cl` config validation; `%ARGO_HOME%` -> `%USERPROFILE%\.argo`. | Spawning compilers, resolving PubGrub graphs, or detecting VS installations. |
| **Portable Packaging, Archives & Caches** | `crates/argo-resolver` (`registry.cppm`, `sparse_registry.cppm`, `git_source.cppm`) | Pure ISO C++23 deterministic POSIX `ustar` `.tar` + RFC 1952 `.gz` writer; `bsdtar`-compatible verified extraction; drive-letter path-traversal rejection; `file:///C:/...` URL normalization; `%ARGO_CACHE_DIR%` -> `%LOCALAPPDATA%\argo\cache` (fallback `%USERPROFILE%\.argo\cache`); bounded rename retries on Git checkouts. | Compiler invocation, manifest `cfg(...)` parsing, or Win32 process spawning. |
| **Windows Toolchains, VS Env & `compdb`** | `crates/argo-compiler` (`toolchain.cppm`, `msvc_env.cppm`, `msvc_toolchain.cppm`, `clang_cl_toolchain.cppm`, `scan_deps.cppm`, `compdb.cppm`) | Extended virtual `Toolchain` naming/depfile/lint/`@rsp` API; shared VS/MSVC/SDK discovery + cached env snapshot; `MsvcToolchain`, Windows `ClangToolchain` (MSVC STL `std.ixx`), `ClangClToolchain`; `cl /scanDependencies` P1689R5 adapter; `clangd`-compatible MSVC `compdb` filtering. | Workspace DAG scheduling, CRT cross-crate policy enforcement, or CLI argument parsing. |
| **Portable Build DAG & Bridges** | `crates/argo-build` (`plan.cppm`, `engine.cppm`, `ops.cppm`, `test_runner.cppm`, `workspace.cppm`, `cc_helper.cppm`, `pkg_config.cppm`, `xrepo.cppm`, `fuzz.cppm`) | Toolchain-driven artifact filenames (`.obj`, `.exe`, `.lib`, `.dll`, `.ifc`), `PATH` (`;`) runtime DLL injection, workspace CRT consistency enforcement, active-target manifest evaluation prior to resolution, Windows `argo.cc` (MSVC + Clang + CMake `--config`), Windows `pkg-config`/`xrepo` parsing, and MSVC `fuzz` error reporting. | Implementing Win32 handles, parsing raw TOML, or emitting shell completion scripts. |
| **Developer Tooling Subcommands** | `crates/argo-tools` (`irim.cppm`, `bloat.cppm`, `doc.cppm`, `doctor.cppm`, `ide.cppm`) | Windows `irim` ASan subset + skip LSan/TSan warning; `bloat` PE `.rdata` support & graceful degradation; `doc --open` Windows launch; `doctor` & `ide` Windows toolchain/SDK/`clangd` probes. | Modifying compiler backend flags or low-level process runners. |
| **CLI, Scaffolding & Plugins** | `crates/argo-cli` (`scaffold.cppm`, `completions.cppm`, `cli.cppm`, `main.cpp`) | Cross-platform `scaffold.cppm` (`[target.'cfg(all(unix, clang))'.profile.dev]`); `powershell` completions; Windows default toolchain priority (`msvc` -> `clang` -> `clang-cl`); `;` + `.exe`/`%PATHEXT%` external plugin lookup; startup UTF-8 console init; `%USERPROFILE%\.argo\bin\*.exe` install root. | Implementing compiler pipelines or filesystem locking primitives. |
| **Bootstrap, Tests & CI** | `CMakeLists.txt`, `CMakePresets.json`, `tests/*.cpp`, `.github/workflows/ci.yml` | CMake 4.1+ compatibility with auto `CMAKE_EXPERIMENTAL_CXX_IMPORT_STD` UUID, compiler-aware `argo_options` (Windows Debug ASan off, `windows-msvc-asan` preset), 57 migrated tests (`ARGO_TEST_TOOLCHAIN`, `[SKIP]` symlink), and `windows-latest` GitHub Actions CI. | Core runtime behavior inside compiled `argo` crates. |

---

## 4. Trust Boundaries, Windows Failure Domains & Isolation

Adapting Argo to Windows introduces five platform-specific failure domains that must be contained strictly at subsystem boundaries:

1. **Win32 Handle Inheritance & Process-Tree Isolation Domain (`win32_process.cppm`)**
   - Under `argo.pool`'s parallel worker threads, passing `bInheritHandles = TRUE` without scoping causes concurrent child processes to inherit unrelated pipe handles from sibling worker threads, producing indefinite EOF hangs. `win32_process.cppm` enforces explicit handle whitelisting via `PROC_THREAD_ATTRIBUTE_HANDLE_LIST`, ensuring each child inherits *only* its own stdio pipes.
   - Windows lacks POSIX process-group cleanup semantics on parent crash/cancellation; every spawned child is assigned to a per-invocation **Job Object** configured with `JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE` so grandchild toolchains (`cl.exe` -> `c1xx.dll` / `link.exe`, `build.cpp` subprocesses, `watch` children) cannot survive parent termination. If Argo itself runs inside a restricted legacy nested job without breakaway permission, `ERROR_ACCESS_DENIED` on `AssignProcessToJobObject` degrades gracefully instead of aborting builds.
   - Pipe reads execute on dedicated concurrent reader threads whenever stdout and stderr are captured separately, eliminating 4 KiB / 64 KiB pipe-buffer deadlocks on verbose compiler diagnostics or test output.

2. **Windows Filesystem Locking & Antivirus/Indexer Contention Domain (`fs.cppm`, `git_source.cppm`)**
   - Windows forbids unlinking or overwriting a currently executing `.exe` (`ERROR_ACCESS_DENIED` / `ERROR_SHARING_VIOLATION`), unlike Unix atomic `rename()` over an open inode. `argo::fs::install_executable` isolates this via the **`.old` rename dance** (Windows permits renaming a running `.exe` within the same volume, then moving the newly built `.exe` into place).
   - Windows Defender and Search Indexer transiently hold read locks on freshly written temp files; atomic replacement helpers apply bounded short retries on sharing/access violations rather than flaking parallel builds or Git checkouts.
   - Advisory `<target_dir>/.argo-lock` serialization uses `LockFileEx`/`UnlockFileEx` with a process-local reentrant thread table (keyed by case-normalized canonical path) so nested workspace/test commands never self-deadlock while concurrent `argo` processes serialize safely.

3. **Archive Integrity & Windows Path-Traversal Security Domain (`registry.cppm`, `sparse_registry.cppm`)**
   - Windows introduces drive-letter relative and absolute paths (`C:escape.txt`, `C:\Windows\...`, `\root\...`) that POSIX-only `/` and `..` checks miss. Archive validation explicitly rejects drive-letter prefixes, backslashes/leading roots, `..` segments, and escaping symlinks/hardlinks before invoking Windows' built-in `bsdtar` (`tar.exe`).
   - Packing uses an internal pure C++23 `ustar` + RFC 1952 `.gz` writer, eliminating any dependency on potentially mismatched/untrusted MSYS2, Git Bash, or BSD `tar`/`gzip` implementations and guaranteeing cross-OS byte-identical SHA-256 digests.

4. **Windows Directory, Environment & VS Toolset Isolation Domain (`global_config.cppm`, `git_source.cppm`, `msvc_env.cppm`)**
   - User-owned persistent state (`config.toml`, installed `%USERPROFILE%\.argo\bin\*.exe`, `.argo-crates.toml`) lives under `%ARGO_HOME%` -> `%USERPROFILE%\.argo`, cleanly segregated from disposable, potentially multi-gigabyte caches (`std` BMIs, Git mirrors, Registry caches, CAS store, VS env snapshots) under `%ARGO_CACHE_DIR%` -> `%LOCALAPPDATA%\argo\cache` (fallback `%USERPROFILE%\.argo\cache`).
   - VS/MSVC/Windows SDK environment variables (`INCLUDE`, `LIB`, `PATH`, `LIBPATH`) are discovered once, snapshotted per `(VS install, MSVC toolset, host/target arch)` into the cache, and injected per child via isolated `CREATE_UNICODE_ENVIRONMENT` blocks (with Windows case-insensitive key merging) — never mutating Argo's global process environment.

5. **ABI, CRT & Tooling Capability Isolation Domain (`argo-compiler`, `argo-build`, `argo-tools`)**
   - Mismatched MSVC C runtimes (`/MDd` vs `/MD` vs `/MTd` vs `/MT`) cause silent heap corruption or linker `LNK2038` failures across static libraries and C++23 `std.ixx` BMIs. Argo validates workspace-wide CRT consistency up front and folds effective CRT mode into both `std_fingerprint` and toolchain fingerprints.
   - Tooling capabilities unavailable on Windows or MSVC (libFuzzer under MSVC, LSan/TSan under Windows `irim`, missing `llvm-size`/`llvm-nm` on pure-MSVC PE/PDB binaries) fail fast or degrade with clear, actionable diagnostics rather than emitting broken POSIX compiler flags.
   - `compile_commands.json` preserves MSVC compile entries for `clangd` while stripping MSVC-proprietary BMI switches (`/interface`, `/ifcOutput`, `/reference`, `/ifcSearchDir`) that cause `clangd` parsing failures.

---

## 5. Architectural Decision Records (ADRs)

### ADR-016: Separate Platform Module Files (`posix_*` / `win32_*`) Over In-File `#ifdef` Monoliths
- **Decision**: Split OS-specific process execution and filesystem watching into dedicated platform files (`posix_process.cppm` / `win32_process.cppm` exporting `argo.process.native`; `posix_watch.cppm` / `win32_watch.cppm` exporting `argo.watch`), selected via CMake `if(WIN32)` and `Argo.toml` `[target.'cfg(...)'.build].exclude`. Keep small localized shims (`fs.cppm` `LockFileEx`, `ui.cppm` console VT) behind `#ifdef _WIN32` inside `crates/argo-core` GMFs only.
- **Rationale**: C++23 named modules compile each `.cppm` into a BMI; isolating `<windows.h>` into Win32-only files prevents Win32 macro contamination, avoids parsing ~300K lines of Windows SDK headers in unrelated modules, keeps POSIX and Win32 code independently readable and maintainable, and dogfoods Argo's own `[target.'cfg(...)']` feature during self-hosting.
- **Trade-off**: Shared platform-independent helpers (e.g., `glob_match`, `is_ignored_path`, `parse_cpu_list`) must live in platform-neutral modules (`process.cppm`) or remain synchronized across the split files; unit test suites enforce identical behavioral contracts across both implementations.

### ADR-017: Three First-Class Windows Compiler Backends (`msvc`, `clang`, `clang-cl`) with `msvc -> clang -> clang-cl` Default Priority
- **Decision**: Support three Windows toolchains behind `Toolchain`: `MsvcToolchain` (`cl.exe`/`link.exe`/`lib.exe`), Windows-adapted `ClangToolchain` (`clang++.exe` GNU driver targeting MSVC ABI with MSVC STL `std.ixx` + `lld-link`/`llvm-lib`), and `ClangClToolchain` (`clang-cl.exe` thin MSVC-flag driver + Clang module pipeline). Auto-select in priority order **`msvc` -> `clang` -> `clang-cl`** on Windows.
- **Rationale**: Visual Studio / Build Tools MSVC is the canonical Windows C++23 module compiler (`std.ixx` ships natively with MSVC and is also consumed by Windows Clang/LLVM). Prioritizing `msvc` matches native Windows developer expectations and works immediately inside Visual Studio environments without requiring an LLVM install, while first-class `clang` and `clang-cl` unlock LLVM sanitizers, libFuzzer, `clangd` parity, and cross-compiler verification.
- **Trade-off**: Maintaining three Windows backends increases toolchain test matrix surface; mitigated by sharing VS/MSVC/SDK discovery (`msvc_env.cppm`), response-file spilling, `Toolchain` artifact-naming defaults, and `ARGO_TEST_TOOLCHAIN`-driven CTest execution.

### ADR-018: Native Windows Directory Split (`%USERPROFILE%\.argo` vs. `%LOCALAPPDATA%\argo\cache`)
- **Decision**: Store user configuration (`config.toml`) and `argo install` binaries (`bin\*.exe`, `.argo-crates.toml`) under `%ARGO_HOME%` -> `%USERPROFILE%\.argo`, and store caches (`std` BMIs, Git mirrors/checkouts, Registry caches, CAS store, VS env snapshots) under `%ARGO_CACHE_DIR%` -> `%LOCALAPPDATA%\argo\cache` (fallback `%USERPROFILE%\.argo\cache`).
- **Rationale**: Mirrors Rustup/Cargo's familiar `%USERPROFILE%\.cargo\bin` ergonomics for user-facing configuration and installed executables while respecting Windows roaming-profile and disk-cleanup conventions by placing multi-gigabyte rebuildable caches in `%LOCALAPPDATA%` (non-roaming local app data).
- **Trade-off**: Windows uses two root paths instead of a single dot-directory; `argo doctor` explicitly prints both resolved roots and cache size breakdowns for instant transparency.

### ADR-019: Cargo-Style `[target.'cfg(...)']` Conditional Tables with Active-Target Resolution Semantics
- **Decision**: Support Cargo-style quoted dotted target sections `[target.'cfg(...)'.<section>]` supporting OS, architecture, compiler backend, and boolean combinators (`all`, `any`, `not`) across `build`, `profile.*`, `*dependencies`, and `lints`. Retain raw `TargetOverride` blocks in `Manifest` during parsing and evaluate them against the active `TargetContext{os, arch, compiler}` prior to PubGrub solving and `Argo.lock` reconciliation.
- **Rationale**: Cross-platform C++ projects (including Argo itself and newly scaffolded `argo new` projects) must express compiler- and OS-specific flags, libraries, and dependencies cleanly in one `Argo.toml`. Deferring evaluation until after CLI `--toolchain` selection allows `compiler` predicates (`cfg(msvc)`, `cfg(all(unix, clang))`) to work accurately, while active-target semantics keep `PubGrub` and `Argo.lock` lean without downloading or validating inaccessible platform-only dependencies.
- **Trade-off**: An `Argo.lock` generated on Windows contains only Windows-active target dependencies (not an all-target union lockfile like multi-platform Cargo lockfiles); this keeps the resolver clean and deterministic while leaving full cross-target union locking as a clean future extension.

### ADR-020: Pure ISO C++23 Deterministic POSIX `ustar` + RFC 1952 `.gz` Writer Over External GNU `tar`/`gzip`
- **Decision**: Replace external GNU `tar --sort=name --mtime=@0 ...` + `gzip -n` invocations in `pack_deterministic_tarball` with a pure ISO C++23 POSIX `ustar` + RFC 1952 `.gz` (stored-block DEFLATE + IEEE CRC-32) writer, while retaining native `bsdtar` (`tar.exe` on Windows, GNU `tar` on Linux) for verified extraction after drive-letter and path-traversal validation.
- **Rationale**: Windows ships `bsdtar` (`C:\Windows\System32\tar.exe`), which lacks GNU `tar`'s `--sort=name`, `--mtime`, `--transform`, and `--force-local` flags, and Windows does not ship standalone `gzip.exe`. Writing deterministic `ustar` + RFC 1952 `.gz` directly in ISO C++23 guarantees zero external packing dependencies and 100% bit-for-bit cross-OS reproducible package checksums.
- **Trade-off**: Uncompressed DEFLATE stored blocks (`BTYPE=00`) trade archive compression ratio for zero algorithmic risk and $O(N)$ linear streaming; source crates are small, and every standard `gzip`/`tar`/`bsdtar` extractor decompresses RFC 1951 stored blocks natively.

### ADR-021: Shared VS/MSVC/SDK Discovery with Cached One-Shot `vcvarsall.bat`/`VsDevCmd.bat` Snapshot
- **Decision**: Reuse the active Visual Studio Developer Shell environment when already present; otherwise discover the latest Visual Studio / Build Tools installation via `vswhere.exe`, execute `vcvarsall.bat` (or `VsDevCmd.bat`) once to snapshot `PATH`/`INCLUDE`/`LIB`/`LIBPATH`/`WindowsSdkDir`/`VCToolsInstallDir`, and cache that snapshot atomically under `%LOCALAPPDATA%\argo\cache\msvc-env\`. Share this module (`argo.toolchain.msvc_env`) across `MsvcToolchain`, Windows `ClangToolchain`, `ClangClToolchain`, `doctor`, and `cc_helper`.
- **Rationale**: Invoking `vcvarsall.bat` on every `argo` command adds 1–3 seconds of batch-script overhead, destroying Argo's sub-10ms incremental experience; conversely, requiring users to manually launch a Developer Command Prompt breaks IDE terminals, PowerShell, and CI ergonomics. Caching the validated snapshot gives zero-setup UX with sub-millisecond warm startup.
- **Trade-off**: Visual Studio updates can change toolset directories; keying the snapshot on VS installation path, MSVC version, architecture, and `cl.exe` `(mtime, size)` automatically invalidates stale snapshots.

### ADR-022: Standard Windows DLL Export Semantics (`__declspec(dllexport)` / `.def`) + Workspace-Consistent `[profile.*].crt`
- **Decision**: Emit Windows `cdylib` targets as `<name>.dll` paired with import library `/IMPLIB:<name>.lib`, relying on standard C/C++ `__declspec(dllexport)` annotations or `.def` files rather than synthesizing non-standard export-all hacks; introduce explicit `[profile.*].crt = "dynamic" | "static"` (defaulting to Debug `/MDd`, Release `/MD`) enforced consistently across the workspace and `std` BMI cache.
- **Rationale**: Explicit `__declspec(dllexport)` / `.def` matches standard Windows ABI practice, avoids brittle symbol-dumping pipelines or 65,535-export COFF overflow errors on C++ template libraries, and keeps `cdylib` boundaries explicit. Enforcing single-CRT consistency eliminates `LNK2038` runtime mismatches across workspace crates and `std.ixx`.
- **Trade-off**: Cross-platform `cdylib` authors must annotate public C-ABI entrypoints with an export macro (standard practice across C/C++ ecosystems).

### ADR-023: Preserve `xrepo` & `pkg-config` on Windows; Defer First-Class `vcpkg` & Keep Windows Debug ASan Opt-In
- **Decision**: Adapt existing `xrepo` and `pkg-config` adapters for Windows escaping, `;` path lists, `.lib` libraries, and MSVC flags while deferring first-class `vcpkg` integration to a follow-up milestone; disable ASan by default on Windows Debug CMake builds (providing an explicit `windows-msvc-asan` preset that strips `/RTC1`) while keeping Linux Debug ASan+UBSan default unchanged.
- **Rationale**: Scoping out `vcpkg` manifest/triplet resolution prevents scope creep while `pkg-config` (`.pc` files, including vcpkg-generated `.pc` paths via `pkg_config_paths`) and `xrepo` already provide working Windows library resolution. On MSVC, `/fsanitize=address` conflicts with `/RTC1` and requires staging `clang_rt.asan_dynamic*.dll` alongside binaries; making Windows ASan opt-in via `windows-msvc-asan` keeps default Windows Debug builds fast and friction-free while preserving ASan verification coverage.
- **Trade-off**: First-class `vcpkg.json` automation arrives in a subsequent milestone, and Windows developers opt into ASan explicitly via `--preset windows-msvc-asan` or `argo irim`.

---

## 6. Phased Delivery Plan, Disjoint Ownership & Definition of Done

Execution decomposes into **six sequential/parallel implementation phases** (plus this upfront design documentation wave) with strictly disjoint file ownership across parallel tracks:

| Phase / Track | Focus & Core Deliverables | Exclusive File Ownership | Dependencies |
| :--- | :--- | :--- | :--- |
| **Wave 0 (`docs`)** | Complete 3-stage Windows Adaptation design documentation (Architecture, Specification, Algorithms) | `docs/architecture/windows-adaptation-architecture.md`, `docs/specifications/windows-adaptation-spec.md`, `docs/algorithms/windows-adaptation-algorithms.md` | Baseline `HEAD` |
| **Phase 1 (`core-os`)** | CMake 4.1+ Windows bootstrap & presets; `crates/argo-core` Win32 process, overlapped watcher, `LockFileEx`/`.old` dance, VT/UTF-8 console, drive-letter & MSVC JSON depfile + core unit tests | `CMakeLists.txt`, `CMakePresets.json`, `crates/argo-core/src/{fs,process,posix_process,win32_process,posix_watch,win32_watch,ui,cas}.cppm`, `tests/{fs,process,ui,cas,watch}_test.cpp` | Baseline `HEAD` (parallel with Wave 0 & Phase 2) |
| **Phase 2 (`toml-resolver`)** | Quoted dotted TOML headers + `Editor`; `cfg(...)` target overrides, `[profile.*].crt`, MSVC `[lints.cxx]`, Windows global config; pure C++23 `ustar`+`.gz` writer, `bsdtar` + drive-letter traversal guard, `file:///C:/...`, `%LOCALAPPDATA%\argo\cache` + unit tests | `crates/argo-toml/src/{toml,manifest,global_config}.cppm`, `crates/argo-resolver/src/{registry,sparse_registry,git_source}.cppm`, `tests/{toml,manifest,global_config,registry,sparse_registry,git_source,resolver}_test.cpp` | Baseline `HEAD` (parallel with Wave 0 & Phase 1) |
| **Phase 3 (`compiler`)** | Extended `Toolchain` virtual API + `@rsp` spilling; shared `msvc_env.cppm`; `MsvcToolchain`; Windows `ClangToolchain`; `ClangClToolchain`; `cl /scanDependencies`; `compdb` MSVC `clangd` stripping + compiler tests | `crates/argo-compiler/src/{toolchain,msvc_env,msvc_toolchain,clang_cl_toolchain,scan_deps,compdb}.cppm`, `tests/{toolchain,scan_deps,compdb}_test.cpp` (+ new `msvc_toolchain_test.cpp`) | Phases 1 & 2 |
| **Phase 4 (`build`)** | Remove hardcoded Unix artifact names/rpath/`:`; `PATH` (`;`) DLL injection; workspace CRT validation; active-target resolution wiring; Windows `cc_helper` (`--config`), `pkg_config`, `xrepo`, MSVC `fuzz` error + build tests | `crates/argo-build/src/{plan,engine,ops,test_runner,workspace,build_script,cc_helper,pkg_config,xrepo,fuzz}.cppm`, `tests/{build,test_cmd,deps,workspace,build_script,cc_helper,pkg_config,xrepo,fuzz_cmd,module_partitions}_test.cpp` | Phase 3 |
| **Phase 5 (`tools-cli`)** | Cross-platform `scaffold.cppm`; `powershell` completions; Windows `irim`, `bloat`, `doc --open`, `doctor`, `ide`; Windows default toolchain priority (`msvc` -> `clang` -> `clang-cl`); `;`/`.exe`/`PATHEXT` plugins; `crates/*/Argo.toml` self-host `cfg(...)` updates + tools/CLI tests | `crates/argo-tools/src/**`, `crates/argo-cli/src/**`, `Argo.toml`, `crates/*/Argo.toml`, remaining `tests/*_test.cpp` | Phase 4 |
| **Phase 6 (`ci-verify`)** | Full 57-test Windows CTest pass (MSVC + Clang via `ARGO_TEST_TOOLCHAIN`), Windows self-hosting (`argo build --release`), `.github/workflows/ci.yml` (`windows-latest` MSVC + Clang + self-host), and Linux regression check | `.github/workflows/ci.yml`, `README.md` (docs links/Windows quickstart) | Phase 5 |

### Definition of Done (Release Gate)
- [ ] Local Windows CMake 4.1+ Ninja builds succeed cleanly for `windows-msvc-debug`, `windows-msvc-release`, `windows-clang-debug`, and `windows-clang-release`.
- [ ] All applicable CTest targets (57 test suites) pass on Windows under both MSVC and Clang (with non-privileged symlink tests cleanly reporting `[SKIP]`).
- [ ] Argo self-hosts natively on Windows via `argo build --release` across its 8-crate workspace.
- [ ] GitHub Actions `windows-latest` CI runs MSVC build/CTest, Clang build/CTest, and self-hosting green alongside existing Linux ASan+UBSan and TSan jobs.
- [ ] Zero regressions on Linux/macOS builds, tests, OSS path-leak hygiene, and deterministic self-hosting.

---

## 7. Stage 1 Exit Gate Checklist

- [x] Unified Phase 2 + Phase 3 Windows Adaptation scope, toolchain priority (`msvc -> clang -> clang-cl`), ecosystem scope (`xrepo`/`pkg-config` retained, `vcpkg` deferred), and Definition of Done defined.
- [x] 8-crate acyclic topology and physical `posix_*`/`win32_*` `<windows.h>` isolation boundary established.
- [x] Single-owner crate placement and explicit non-responsibilities assigned across all 8 crates, CMake, tests, and CI.
- [x] Windows trust boundaries, handle/Job-Object/FS-locking/archive/CRT failure domains mapped.
- [x] All eight irreversible architectural trade-offs captured in **ADR-016** through **ADR-023**.
- [x] Disjoint 6-phase implementation plan and DoD release gate defined with zero stage bleed.
