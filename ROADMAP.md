# Argo Roadmap

**Argo** is built around a focused thesis: **a safety-first, module-native C++23 build system** with Cargo-grade ergonomics, sound incremental builds, and zero third-party C++ runtime dependencies.

This roadmap outlines Argo's current capabilities across Linux, Windows, and macOS alongside remaining toolchain and ecosystem milestones.

---

## Current Focus (`v0.1.x` — Linux, Windows & macOS)

Argo supports **Linux** (`x86_64` / `aarch64` with Clang 21+ `libc++` + `lld`), **Windows** (`x86_64` / `aarch64` with native MSVC `cl.exe`, Clang MSVC ABI, and `clang-cl`), and **macOS** (Homebrew LLVM). Active work in `v0.1.x` focuses on deepening module developer experience, incremental soundness, and built-in safety/performance guardrails:

- **Multi-Edition C++ Support (`11` / `14` / `17` / `20` / `23` / `26`, default `23`)**
  - Delivered per-package `[package].edition` (and `[workspace.package].edition`) selection plus `argo new`/`argo init --edition <ver>` scaffolding across C++11–C++26, automatically gating module scanning and `import std;` by edition while supporting mixed-edition workspaces (e.g., C++23 applications linking C++11/14/17 header+source crates).
- **C++23 Module UX & Incremental Correctness**
  - Zero-config `import std;` caching with canonicalized host/target fingerprints (including hybrid x86 `-march=native` canonicalization).
  - Sound incremental rebuilds combining Early-Cutoff BMI restat, `-MMD -MF` header depfiles across `src/`, `tests/`, `benches/`, and `examples/`, and optional module-aware CAS (`--cas`).
  - **Build Observability**: expanding `--timings` with upcoming **`--explain` rebuild attribution** (explaining *why* each BMI, object, or link step ran) and **module interface bloat analysis** (identifying overly broad BMIs and expensive transitive exports).
- **Out-of-the-Box Safety & Performance Guardrails**
  - First-class `[lints]` manifest presets with automatic `-isystem` isolation for third-party headers so strict project warnings never break on external dependencies.
  - Integrated memory/concurrency verification (`argo irim` for ASan/UBSan/TSan) and coverage-guided fuzzing (`argo fuzz` with libFuzzer + ASan/UBSan).
  - Reproducible performance engineering (`argo bench --pin`, `--repeat`, `--save-baseline`, `--baseline`, `--fail-on-regression`) and binary/symbol size auditing (`argo bloat`).

---

## Toolchain & Platform Expansion Roadmap

Argo's architecture isolates compiler-specific behavior behind the `Toolchain` interface (`crates/argo-compiler/src/toolchain.cppm`) and OS-specific primitives inside `crates/argo-core`. Expansion is structured into three incremental phases designed to be broken directly into engineering workstreams.

### Phase 1 — First-Class GCC 15+ Support (Linux)

**Existing Foundation**
- `crates/argo-compiler/src/gcc_toolchain.cppm` already implements `GccToolchain` for `g++-15` + `libstdc++` (`bits/std.cc`), P1184 `-fmodule-mapper=` module mapping, Early-Cutoff `.gcm` commits, and canonical `-march=native` flag normalization.

**Remaining Work**
- **Preprocessor-Aware Module Scanning**: Wire GCC's native `-fdeps-format=p1689r5` dependency scanning into the dual-engine scanner (`crates/argo-compiler/src/scan_deps.cppm`) so macro-guarded `import` directives work without requiring `clang-scan-deps`.
- **Capability Reporting for LLVM-Only vs. GCC-Native Tooling**: Provide clear diagnostics and `argo doctor` capability reporting distinguishing GCC-native sanitizers (`asan`, `ubsan`, `tsan` via `argo irim`) from LLVM-specific tooling (`msan`, libFuzzer `argo fuzz`, `clang-tidy` `argo clippy`, LLVM symbol/size analyzers in `argo bloat`).
- **LSP / `clangd` Interop**: Establish a clean Clang-compatible `compile_commands.json` fallback story so GCC-primary Linux projects still get accurate `clangd` navigation.
- **CI Coverage**: Add a full Ubuntu `g++-15` build and test matrix job in GitHub Actions alongside Clang 21.

---

### Phase 2 — Windows Portability Layer + Clang/LLVM (`clang++` / `clang-cl`) — **Core Delivered**

> **Status**: The Win32 OS portability layer, Windows artifact/`@rsp`/path pipeline, pure C++23 `.tar.gz` packager, Windows Clang (`clang++` MSVC ABI) & `clang-cl` backends, PowerShell completions, and full 57-test Windows CTest + self-hosting suite are **delivered**. See [`docs/architecture/windows-adaptation-architecture.md`](docs/architecture/windows-adaptation-architecture.md).

**Delivered**
- **Win32 OS Abstraction Boundary (`crates/argo-core/src/`)**:
  - `win32_process.cppm` (`argo.process.native`): `CreateProcessW` with quoted escaping, dual-pipe stdout/stderr capture, Job Objects (`JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE`), `PATH` runtime DLL search-path injection, and `CREATE_SUSPENDED` + `SetProcessAffinityMask` for `argo bench --pin`.
  - `win32_watch.cppm` (`argo.watch`): overlapped `ReadDirectoryChangesW` debounced recursive watcher for `argo watch`.
  - `ui.cppm` & `fs.cppm`: UTF-8 console & Virtual Terminal activation (`ENABLE_VIRTUAL_TERMINAL_PROCESSING`), `LockFileEx` target-dir locking, and `.old` running-executable self-upgrade in `argo install`.
- **Windows Artifacts, Response Files & Portability**:
  - `.exe`, `.lib`, and `.dll` naming across planner, linker, installer, test/bench/example runners, and `argo.cc` (`cc_helper.cppm` with `--config` for multi-config CMake generators).
  - Automatic UTF-8 `@rsp` response-file spilling above Windows' 32 KiB command-line limit and drive-letter-safe Makefile `.d` depfile parsing.
  - Pure ISO C++23 deterministic `ustar` + RFC 1952 `.gz` packager (zero external `tar`/`gzip` during `argo publish`), drive-letter traversal hardening, and `file:///C:/...` URL normalization.
  - Windows-adapted `ClangToolchain` (`clang++.exe` MSVC ABI) and `ClangClToolchain` (`clang-cl.exe`), Windows `pkg-config`/`xrepo` handling, and `argo completions powershell`.

**Remaining Follow-Up**
- **First-Class `vcpkg` Integration**: Manifest/triplet integration resolving Windows `.lib` import/static archives, include roots, preprocessor defines, and automatic runtime `.dll` staging alongside executables.

---

### Phase 3 — Native MSVC (`cl.exe` / `link.exe` / `lib.exe`) Toolchain — **Core Delivered**

> **Status**: Native MSVC (`MsvcToolchain`), zero-setup Visual Studio / Windows SDK discovery (`vs_env.cppm`), cross-platform `[target.'cfg(...)'.*]` manifests, `[profile.*].crt`, cross-backend `[lints.cxx]` translation, full 57-test dual-backend CTest, Windows self-hosting (`argo build --release`), and `windows-latest` GitHub Actions CI are **delivered**.

**Delivered**
- **Toolchain Implementation & Zero-Setup Discovery**:
  - `MsvcToolchain : public Toolchain` (`crates/argo-compiler/src/msvc_toolchain.cppm`) paired with `vs_env.cppm` (`vswhere.exe` discovery + atomic cached `{PATH, INCLUDE, LIB}` snapshots under `%LOCALAPPDATA%\argo\cache\vs_env\`), running cleanly from plain non-Developer shells as well as activated Developer Command Prompts.
- **Native C++23 Module & Header Dependency Pipeline**:
  - P1689R5 preprocessor-aware scanning via `cl.exe /scanDependencies`.
  - `std.ixx` and user module interface/partition compilation via `/interface` / `/internalPartition` + `/ifcOutput` + `/reference` with Early-Cutoff `.ifc` commits.
  - Header dependency tracking via `/sourceDependencies <obj>.dep.json` (`parse_msvc_depfile_json`).
- **Flag, Lint, CRT & Cross-Platform Manifest Layer**:
  - `[package].edition` mapping (`/std:c++14`..`/std:c++23preview`/`/std:c++latest` with automatic `/std:c++23preview` probing), portable `[lints.cxx]` translation (`LintBackend::Msvc`), workspace-consistent `[profile.*].crt` (`/MD`/`/MDd`/`/MT`/`/MTd`), Cargo-style `[target.'cfg(...)'.*]` manifest sections, and `clangd`-compatible `compdb` sanitization.
- **Windows CI & Self-Hosting**:
  - GitHub Actions `windows-latest` jobs (`windows-msvc` and `windows-clang`) running all 57 CTest suites, native Windows self-hosting (`argo build --release`), and end-to-end `argo new`/`build`/`run` smoke verification.

**Remaining Follow-Up**
- **Windows Release Distribution**: Extend `.github/workflows/release.yml` to publish prebuilt `x86_64-pc-windows-msvc` release archives alongside Linux releases.

---

## Contributing

Platform and toolchain contributions—especially around Phase 1 (GCC 15+ CI & P1689R5 scanning), `vcpkg` integration, and Windows release packaging—are welcome. See the design documents linked in [`README.md`](README.md#design-documentation) for subsystem architecture, specifications, and build-engine invariants.
