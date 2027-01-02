# Argo Roadmap

**Argo** is built around a focused thesis: **a safety-first, module-native C++23 build system** with Cargo-grade ergonomics, sound incremental builds, and zero third-party C++ runtime dependencies.

This roadmap outlines Argo's near-term priorities on Linux/macOS and a concrete, phased plan for expanding first-class toolchain and Windows platform support.

---

## Current Focus (`v0.1.x` — Linux / macOS with Clang 21+)

Argo's primary production target today is Linux (`x86_64` / `aarch64`) and macOS with Clang 21+ (`libc++` + `lld`). Active work in `v0.1.x` focuses on deepening module developer experience, incremental soundness, and built-in safety/performance guardrails:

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

### Phase 2 — Windows Portability Layer + Clang/LLVM (`clang++` / `clang-cl`)

> **Recommended first Windows milestone**: Bringing up Windows on Clang/LLVM (`clang++` / `clang-cl`) isolates the OS portability layer from MSVC compiler-driver differences and reuses ~80% of Argo's existing module, depfile, CAS, and `clangd` LSP logic.

**1. OS Abstraction Boundary (`crates/argo-core/src/`)**

Only four POSIX-dependent modules currently sit between Argo and native Windows execution:

| Existing Module | Current POSIX Mechanism | Windows Target Implementation |
| :--- | :--- | :--- |
| `crates/argo-core/src/posix_process.cppm` & `process.cppm` | `fork`/`execvp`, `pipe`, `waitpid`, `LD_LIBRARY_PATH` / `DYLD_LIBRARY_PATH`, `sched_setaffinity` | Win32 `CreateProcessW` with quoted argument escaping, anonymous pipes for stdout/stderr capture, **Job Objects** (`JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE`) for deterministic process-tree cleanup, `PATH` runtime DLL search-path injection, and `SetThreadAffinityMask` for `argo bench --pin`. |
| `crates/argo-core/src/posix_watch.cppm` | Linux `inotify` / POSIX polling fallback | Win32 `ReadDirectoryChangesW` (overlapped I/O with debounced recursive watch) for `argo watch`. |
| `crates/argo-core/src/ui.cppm` | POSIX `isatty` / ANSI escape assumptions | Win32 console detection (`GetConsoleMode`) and Virtual Terminal activation (`SetConsoleMode` with `ENABLE_VIRTUAL_TERMINAL_PROCESSING`). |

**2. Windows Artifact & Command-Line Conventions**
- **Executable & Library Suffixes**: Support `.exe` binaries, `.lib` static archives and import libraries, and `.dll` shared libraries (`[lib] crate-type = ["staticlib", "cdylib"]`) across the planner, linker, installer (`argo install`), and test/bench/example runners.
- **Response Files (`@file`)**: Automatically emit UTF-8 `@rsp` files for compiler and linker invocations approaching Windows' 32 KiB `CreateProcessW` command-line limit.
- **Path Normalization**: Handle drive letters, `\` vs `/` canonicalization in depfiles / `.scan_cache` / `compile_commands.json`, and case-insensitive path comparisons for incremental staleness checks.

**3. Windows Third-Party Dependency Bridges**
- First-class **`vcpkg`** and **`xrepo`** integration resolving Windows `.lib` import/static archives, include roots, preprocessor defines, and runtime `.dll` staging/copying alongside executables.

---

### Phase 3 — Native MSVC (`cl.exe` / `link.exe` / `lib.exe`) Toolchain

Once the Phase 2 Windows portability layer is in place, native MSVC support adds a third compiler backend cleanly alongside `ClangToolchain` and `GccToolchain`:

- **Toolchain Implementation & Discovery**
  - Implement `MsvcToolchain : public Toolchain` (`crates/argo-compiler/src/msvc_toolchain.cppm`).
  - Discover Visual Studio / Build Tools installations via `vswhere.exe` (locating `cl.exe`, `link.exe`, `lib.exe`, and `VC/Tools/MSVC/<ver>/modules/std.ixx`), importing or caching the target `INCLUDE`, `LIB`, and `PATH` environment without requiring a pre-activated Developer Command Prompt.
- **Native C++23 Module & Header Dependency Pipeline**
  - **Module Scanning**: Invoke `cl.exe /scanDependencies <file.json>` and feed the resulting P1689R5 JSON directly into Argo's existing P1689R5 module graph builder.
  - **BMI Compilation & Consumption**: Compile `std.ixx` and user module interfaces with `/interface /ifcOutput <mod>.ifc` and pass transitive dependencies via `/reference <mod>=<path>.ifc`, preserving Early-Cutoff restat on `.ifc` outputs.
  - **Header Dependency Tracking**: Emit `/sourceDependencies <obj>.dep.json` and add a JSON header-dependency parser alongside Argo's existing Makefile `.d` parser for incremental invalidation across `src/`, `tests/`, `benches/`, and `examples/`.
- **Flag, Lint & CRT Translation Layer**
  - Map `[package].edition` (`11`/`14`/`17`/`20`/`23`/`26`) to MSVC `/std:c++*` flags (`/std:c++14`, `/std:c++17`, `/std:c++20`, `/std:c++23preview` / `/std:c++latest`).
  - Translate portable `[lints]` presets and common `[profile.*]` settings to MSVC flags (`/W4`, `/external:I`, `/external:W0`, `/O2`, `/Zi`, `/permissive-`, `/WX`).
  - Enforce CRT linkage consistency across workspace crates and native C/C++ dependencies (`/MD` vs `/MDd` vs `/MT`).
  - Support target-gated `[profile]` and `[build]` flag sections in `Argo.toml` so cross-platform projects can express compiler-specific tuning cleanly without breaking portability.
- **Windows CI & Release Distribution**
  - Add GitHub Actions Windows runners (`windows-latest`) executing the full unit + E2E test suite for both `clang-cl` and native MSVC.
  - Publish prebuilt `x86_64-pc-windows-msvc` release archives alongside Linux releases.

---

## Contributing

Platform and toolchain contributions—especially around Phase 1 (GCC 15+ CI & P1689R5 scanning) and Phase 2–3 (Windows portability & MSVC)—are welcome. See the design documents linked in [`README.md`](README.md#design-documentation) for subsystem architecture, specifications, and build-engine invariants.
