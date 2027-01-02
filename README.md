# Argo

**Argo** is a **module-native build system for modern C++** with a familiar Cargo-style workflow, written in ISO C++23 modules (`import std;`) with **zero third-party C++ runtime dependencies**.

Argo focuses on first-class C++23 named modules, sound incremental dependency tracking (BMIs + `-MMD -MF` headers + Early-Cutoff restat), seamless interop with existing header-only/C/CMake libraries, build-graph timing observability (`--timings`), integrated fuzzing/sanitizers, and automatic IDE/LSP (`clangd`) configuration.

---

## Highlights

### First-Class C++23 Named Modules & Build Engine
- **Multi-Toolchain Cross-Platform Support**:
  - **Linux & macOS**: `clang++` + `libc++` (`std.cppm`, primary) and `g++ 15+` + `libstdc++` (`bits/std.cc` via P1184 module mapper).
  - **Windows**: Native **MSVC** (`cl.exe` / `link.exe` / `lib.exe` with `std.ixx`, `.ifc` BMIs, `/scanDependencies`, and `/sourceDependencies`), **Clang MSVC ABI** (`clang++.exe` + `lld-link`), and **`clang-cl`** — with zero-setup Visual Studio / Windows SDK discovery via `vswhere.exe`.
- **Global `std` Module Cache**: Compiles `std.pcm` / `std.ifc` / `std.gcm` once per compiler/ABI/CRT fingerprint and reuses it across all projects.
- **Dual-Engine Module Scanner**: Fast zero-subprocess scanner for primary interfaces (`export module`), implementation units (`module foo;`), and partitions (`foo:part` / `import :part;`), with automatic fallback to `clang-scan-deps` or MSVC `cl.exe /scanDependencies` (P1689R5) when preprocessor conditionals guard module directives.
- **Cross-Platform Target Configuration**: Cargo-style `[target.'cfg(...)'.*]` tables (`windows`, `unix`, `linux`, `macos`, `msvc`, `clang`, `clang-cl`, `gcc`, `all(...)`/`any(...)`/`not(...)`), `[profile.*].crt` (`dynamic`/`static`), and portable `[lints.cxx]` flag translation across GNU/Clang and MSVC.
- **Early-Cutoff BMI Builds & Parallel DAG**: Commits BMIs only when contents change, preventing unnecessary downstream rebuilds across a unified cross-package compilation DAG.
- **Content-Addressed Storage (CAS)**: Opt-in native module-aware CAS cache (`--cas` / `ARGO_CAS=1`) with SHA-256 action keys, header depfile tracking, and LRU eviction.
- **Optimization & Native C/C++ Interop**: Thin/Fat LTO (`[profile.*].lto`), two-phase PGO (`--pgo-generate` / `--pgo-use`), mixed `.c` C17 sources, and `[lib] crate-type = ["lib", "staticlib", "cdylib"]`.

### Cargo-Style Workspaces & Package Management
- **Declarative Manifests & Deterministic Lockfiles**: `Argo.toml` + `Argo.lock` with `--locked`, `--frozen`, and `--offline` modes, multi-crate `[workspace]` inheritance, and additive `[features]` unification (`-DARGO_FEATURE_*`).
- **PubGrub CDCL Version Solver**: SemVer 2.0 range algebra with human-readable conflict derivation traces.
- **Flexible Dependency Sources**:
  - Sparse HTTP/File (`sparse+https://`, `sparse+file://`) and sharded Git registries (`publish`, `search`, `yank`).
  - Shallow Git dependencies (`tag`, `branch`, `rev`) and local path dependencies.
  - **Bare Git & Path dependencies without `Argo.toml`**: Consume header-only or source-based upstream C/C++ repositories directly via `include_dirs`, `sources`, `defines`, `links`, and `rpath`.
  - **Built-in Top-30+ C++ Library Catalog**: Waterfall resolution across workspace `.argo/aliases.toml`, user `~/.argo/aliases.toml`, and 32 curated C++ libraries (`nlohmann-json`, `fmt`, `spdlog`, `cli11`, `doctest`, `glm`, `eigen`, `entt`, `asio`, `yyjson`, `glaze`, and more) with dynamic Git tag discovery.
  - **System & Ecosystem Bridges**: First-class `pkg-config` and `xrepo` integration, plus compiled `build.cpp` build scripts with the built-in zero-dependency `argo.cc` C/CMake helper module.

### Integrated Developer Tooling
Argo ships **33 built-in subcommands** plus `$PATH` external plugin discovery (`argo-<name>`):

| Category | Subcommands |
| :--- | :--- |
| **Build & Execute** | `new`, `init`, `build` (`--timings`), `run`, `check`, `clean` |
| **Test, Bench & Safety** | `test`, `bench`, `fuzz` (libFuzzer + ASan + UBSan), `irim` (ASan/UBSan + TSan suite), `deny` |
| **Code Quality & Docs** | `fmt` (`clang-format`), `clippy` (`clang-tidy`), `fix`, `watch` (`inotify` / `ReadDirectoryChangesW`), `doc` (static HTML + search) |
| **Dependencies & Registries** | `add`, `remove`, `update`, `fetch`, `tree` (`--modules`), `publish`, `search`, `yank` |
| **IDE, Metadata & Distribution** | `ide` (clangd / Zed / VS Code / Neovim), `compdb`, `metadata` (JSON), `doctor`, `install`, `uninstall`, `completions` (`bash`/`zsh`/`fish`/`powershell`), `version`, `help` |

---

## Quick Start

```bash
# 1. Create a new C++23 module project (auto-configures clangd & compile_commands.json)
argo new hello && cd hello

# 2. Add a dependency (from the built-in catalog, GitHub shorthand, Git URL, registry, pkg-config, or xrepo)
argo add nlohmann/json

# 3. Build and run
argo build
argo run

# 4. Run unit/integration tests and memory-safety sanitizer checks
argo test
argo irim

# 5. Run a libFuzzer target under ASan + UBSan
argo fuzz fuzz_target --max-time 30

# 6. Inspect workspace & resolved dependency graph as JSON
argo metadata --no-deps
```

---

## Installation & Building from Source

### Prebuilt Binary (Linux x86_64)
Download the standalone tarball (statically linked against `libc++`/`libc++abi`, no CMake or `libc++.so` required at runtime) from [GitHub Releases](https://github.com/EthanNOV56/argo/releases):

```bash
curl -LO https://github.com/EthanNOV56/argo/releases/latest/download/argo-v0.1.0-x86_64-unknown-linux-gnu.tar.gz
tar -xzf argo-v0.1.0-x86_64-unknown-linux-gnu.tar.gz
install -Dm755 argo-v0.1.0-x86_64-unknown-linux-gnu/argo ~/.local/bin/argo
argo --version
argo doctor
```

### Requirements (Building from Source)
- **OS**: Linux (`x86_64` / `aarch64`), **Windows** (`x86_64` / `aarch64`, native MSVC, Clang MSVC ABI, and `clang-cl`), or macOS (Homebrew LLVM; POSIX polling watch fallback)
- **Build Bootstrap**: CMake 4.1+ (4.2+ on Linux), Ninja
- **C++23 Module Compiler** (one of):
  - **Clang 19+** (Linux/macOS: Clang 21 + `libc++` `std.cppm` + `lld`; Windows: Clang 20+ + MSVC STL `std.ixx` + `lld-link`, via `clang++` or `clang-cl`)
  - **MSVC** (Visual Studio 2022 / Build Tools with C++23 `std.ixx`, `cl.exe`, `link.exe`, `lib.exe`)
  - **GCC 15+** (`libstdc++` `bits/std.cc`)
- **Optional Companion Tools** (probed lazily by the subcommands that use them): `git`, `curl`, `tar`, `pkg-config`, `clang-format`, `clang-tidy`, `clang-scan-deps`, `llvm-profdata`, `xrepo`, `sccache`.

### 1. CMake Bootstrap & Test Suite

**Linux / macOS:**
```bash
# Ubuntu/Debian with clang++-21 (or use `debug-clang` for default `clang++` in PATH):
cmake --preset debug
cmake --build --preset debug
ctest --preset debug --output-on-failure

# Run a single crate's tests via CTest labels (e.g. argo-core, argo-build, argo-cli):
ctest --preset debug -L argo-core --output-on-failure

# Optional ThreadSanitizer suite:
cmake --preset tsan && cmake --build --preset tsan && ctest --preset tsan --output-on-failure
```

**Windows (from Visual Studio Developer PowerShell / `VsDevCmd.bat -arch=amd64`):**
```powershell
# Native MSVC (cl.exe):
cmake --preset windows-msvc-debug
cmake --build --preset windows-msvc-debug
ctest --preset windows-msvc-debug --output-on-failure

# Or Clang targeting the MSVC ABI (clang++.exe):
cmake --preset windows-clang-debug
cmake --build --preset windows-clang-debug
ctest --preset windows-clang-debug --output-on-failure
```

### 2. Self-Hosted Release Build & Install
Once the bootstrap binary is built, Argo compiles and installs itself directly from `Argo.toml` (on Windows, Argo discovers Visual Studio / Windows SDK automatically via `vswhere.exe` even from a plain PowerShell prompt):

```bash
# Linux / macOS:
./build/debug/argo build --release
./build/debug/argo test --workspace          # or `argo test -p <crate>` for one crate
./target/release/argo install --path . --force
```

```powershell
# Windows (defaults to MSVC; pass --toolchain clang or --toolchain clang-cl to switch):
.\build\windows-msvc-debug\argo.exe build --release
.\build\windows-msvc-debug\argo.exe test --workspace   # or `argo test -p <crate>`
.\target\release\argo.exe install --path . --force
```

Verify your installation and host environment:

```bash
argo --version
argo doctor
```

---

## Workspace Architecture

Argo dogfoods its own pure virtual multi-package workspace layout (with zero root `src/`, `tests/`, or `fuzz/` directories), partitioned into **eight single-owner crates** under `crates/` arranged in a strict acyclic dependency graph:

```mermaid
flowchart TD
    CLI["crates/argo-cli<br/>CLI frontend, scaffolding, completions, argo binary & fuzzers"]
    TOOLS["crates/argo-tools<br/>fmt, clippy, fix, doc, doctor, ide, irim, deny, tree, bloat, migrate, metadata, catalog, pkg_ops"]
    BUILD["crates/argo-build<br/>DAG planner, build engine, workspace, build scripts, test/fuzz runners, pkg-config, xrepo"]
    COMP["crates/argo-compiler<br/>module scanner, P1689R5 scan-deps, VS env, Clang/GCC/MSVC/clang-cl toolchains, compdb"]
    RES["crates/argo-resolver<br/>PubGrub CDCL solver, features, Git & Sparse/Git registries"]
    SEM["crates/argo-semver<br/>SemVer 2.0 parser & disjoint-interval VersionSet algebra"]
    TOML["crates/argo-toml<br/>TOML 1.0 parser, comment-preserving editor, manifests & lockfiles"]
    CORE["crates/argo-core<br/>fs, DAG, thread pool, native process, inotify/Win32 watch, CAS, SHA-256, JSON, UI"]

    CLI --> TOOLS
    TOOLS --> BUILD
    BUILD --> COMP
    BUILD --> RES
    COMP --> CORE
    RES --> SEM
    RES --> TOML
    RES --> CORE
    TOML --> CORE
```

| Crate | Path | Responsibility |
| :--- | :--- | :--- |
| **`argo-core`** | [`crates/argo-core`](crates/argo-core) | Filesystem primitives (`flock` / `LockFileEx`), DAG & parallel thread pool, native POSIX/Win32 subprocess runner, `inotify` / `ReadDirectoryChangesW` watcher, generic SHA-256 CAS store, SHA-256, JSON, TTY UI, and zero-dep test harness. |
| **`argo-semver`** | [`crates/argo-semver`](crates/argo-semver) | SemVer 2.0 version parsing/ordering and canonical disjoint-interval `VersionSet` algebra. |
| **`argo-toml`** | [`crates/argo-toml`](crates/argo-toml) | Practical TOML 1.0 parser (with quoted dotted target tables), comment-preserving line-span editor, `Argo.toml` (`cfg(...)`, CRT, lints), `Argo.lock`, and global config models. |
| **`argo-compiler`** | [`crates/argo-compiler`](crates/argo-compiler) | Dual-engine C++23 module scanner, P1689R5 `clang-scan-deps` & MSVC `/scanDependencies` drivers, VS/SDK discovery, Clang/GCC/MSVC/`clang-cl` toolchains, and `compile_commands.json` generator. |
| **`argo-resolver`** | [`crates/argo-resolver`](crates/argo-resolver) | PubGrub CDCL dependency solver, additive feature unification, Git source cache, sharded Git Index & Sparse HTTP/File registries. |
| **`argo-build`** | [`crates/argo-build`](crates/argo-build) | Unified cross-package DAG planner, incremental Early-Cutoff build engine, `--timings`, workspace loader, `build.cpp` / `argo.cc`, `pkg-config`/`xrepo` bridges, and test/fuzz runners. |
| **`argo-tools`** | [`crates/argo-tools`](crates/argo-tools) | Developer tooling subcommands: `fmt`, `clippy`, `fix`, `doc`, `doctor`, `ide`, `irim`, `deny`, `tree`, `bloat`, `bench` baselines, `metadata`, `migrate`, built-in library catalog, and `add`/`remove`/`update` package ops. |
| **`argo-cli`** | [`crates/argo-cli`](crates/argo-cli) | CLI parser (33 subcommands + plugin dispatch), `new`/`init` scaffolding, shell completions, `argo` executable entrypoint, and libFuzzer harnesses (`crates/argo-cli/fuzz/`). |

### Design Documentation

Argo's subsystems follow a structured Architecture → Specification → Algorithm design workflow:

- **Roadmap**:
  - [Toolchain & Platform Roadmap](ROADMAP.md) (Linux/macOS focus, GCC 15+, Windows portability, and native MSVC)

- **Architecture**:
  - [Cargo-Parity Architecture (Core & Tiers 1–3)](docs/architecture/cargo-parity-architecture.md)
  - [Diagnostics, Features, C/C++ Interop, CAS, LTO/PGO & Sparse Registry Architecture](docs/architecture/v0.3-to-v0.5-architecture.md)
  - [Windows Adaptation Architecture (Phase 2 + Phase 3)](docs/architecture/windows-adaptation-architecture.md)
- **Specifications**:
  - [Cargo-Parity Specification](docs/specifications/cargo-parity-spec.md)
  - [Diagnostics, Features, C/C++ Interop, CAS, LTO/PGO & Sparse Registry Specification](docs/specifications/v0.3-to-v0.5-spec.md)
  - [Windows Adaptation Specification (Phase 2 + Phase 3)](docs/specifications/windows-adaptation-spec.md)
- **Algorithms**:
  - [Cargo-Parity Algorithms & Mechanisms](docs/algorithms/cargo-parity-algorithms.md)
  - [Diagnostics, Features, C/C++ Interop, CAS, LTO/PGO & Sparse Registry Algorithms](docs/algorithms/v0.3-to-v0.5-algorithms.md)
  - [Windows Adaptation Algorithms & Mechanisms (Phase 2 + Phase 3)](docs/algorithms/windows-adaptation-algorithms.md)

---

## License

Dual-licensed under either of:

- Apache License, Version 2.0 ([LICENSE-APACHE](LICENSE-APACHE) or <http://www.apache.org/licenses/LICENSE-2.0>)
- MIT License ([LICENSE-MIT](LICENSE-MIT) or <http://opensource.org/licenses/MIT>)

at your option.
