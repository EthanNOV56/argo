# Argo Cargo-Parity Architecture (Tiers 1–3)

> **Stage 1 — Architecture Document (*Where & Why*)**  
> **Scope**: Full Tier 1 (Daily Productivity & Dependency/Install Loop), Tier 2 (Workspace, Dual-Engine Module Scanning, Examples/Benches, Multi-Toolchain), and Tier 3 (Practical TOML 1.0, `build.cpp` Build Scripts, Git Index Registry & PubGrub SemVer Solver).  
> **Out of Scope**: Exact CLI grammars, wire/file schemas, public API signatures, and error taxonomies (deferred to **Stage 2 — Specification**); internal data structures, PubGrub CDCL mechanics, CST edit algorithms, and cache layouts (deferred to **Stage 3 — Algorithm**).

---

## 1. Architectural Vision & Design Invariants

`argo` evolves from a fast single-package C++23 module build tool (Slices 0–13) into a complete, daily-driver Cargo-equivalent C++23 package manager and build system while preserving four non-negotiable invariants:

1. **Zero Third-Party C++ Source Dependencies in Core**: `argo` itself compiles purely with ISO C++23 (`import std;`) plus its minimal POSIX process/TTY shim. External ecosystem tools are always invoked across the `ProcessRunner` boundary.
2. **Deterministic & Bit-for-Bit Reproducible Self-Hosting**: Compiling `argo` with itself across concurrency levels (`Stage 1 == Stage 2 == -j 1`) remains bit-for-bit identical, and `CMakeLists.txt` remains a first-class bootstrap path.
3. **Pareto Non-Regression on Slice 13 Speed-of-Light Performance**: Every new capability (Workspace, `build.cpp`, `pkg-config`, dual-engine scanner, lockfiles, Registry) must pay zero overhead when unused and preserve Early-Cutoff BMI restat, unified cross-package DAG compilation, and `< 5ms` no-op scans.
4. **Dogfooding via Multi-Package Workspace**: `argo` itself restructures into a multi-package Workspace in Tier 2, proving Workspace resolution, shared `target/`, and unified cross-crate compilation on its own codebase on every build and test run.

---

## 2. Layered System Topology & Crate Boundaries

When `argo` transitions to a multi-package Workspace (Slice 18), its modules partition into **five single-owner crates** arranged in a strict Directed Acyclic Graph (DAG). Prior to Slice 18, these same boundaries are enforced as clean subdirectories/module namespaces under `src/` so the eventual physical split into `crates/` is a mechanical move with zero circular dependencies.

```mermaid
flowchart TD
    CLI["argo (root binary crate)<br/>CLI parsing, terminal UI, command dispatch,<br/>fmt, clippy, tree, add/remove, install, publish"]
    BUILD["argo-build (build & orchestration layer)<br/>Workspace loader, build.cpp runner, pkg-config,<br/>dual-engine planner, unified DAG engine,<br/>test/bench/example runner, compdb"]
    COMP["argo-compiler (toolchain & scanning layer)<br/>ClangToolchain, GccToolchain, wrapper (sccache),<br/>fast module scanner, clang-scan-deps adapter, compdb"]
    RES["crates/argo-resolver<br/>PubGrub SemVer solver, Git/Registry/Path source<br/>abstractions, Registry index client, Archive/Cache"]
    SEM["crates/argo-semver<br/>SemVer 2.0 versions, comparators & ranges"]
    TOML["crates/argo-toml<br/>TOML 1.0 parser + comment-preserving editor,<br/>Manifest, Workspace, Lockfile, User Config"]
    CORE["crates/argo-core<br/>fs, graph, pool, process/posix_process,<br/>JSON parser, SHA-256, terminal/ANSI/TTY, test harness"]

    CLI --> BUILD
    CLI --> RES
    CLI --> TOML
    CLI --> CORE

    BUILD --> COMP
    BUILD --> RES
    BUILD --> TOML
    BUILD --> CORE

    COMP --> CORE

    RES --> SEM
    RES --> TOML
    RES --> CORE

    TOML --> CORE
    SEM --> CORE
```

### Strict Dependency Direction Rules
- **No Upward Imports**: Lower layers never know about higher layers (`argo-core` never imports `argo-toml` or `argo-compiler`; `argo-semver` has no knowledge of TOML, Git, or Registry protocols).
- **Single Subprocess Boundary**: Every external executable (`clang++`, `g++`, `ar`, `clang-format`, `clang-tidy`, `clang-scan-deps`, `pkg-config`, `git`, `tar`, `curl`, `sccache`, and compiled `build.cpp` / test / bench / user binaries) is launched exclusively through `argo-core`'s `ProcessRunner` abstraction. No upper layer directly calls `std::system`, `posix_spawn`, or `popen`.
- **Single Configuration Authority**: All TOML parsing and comment-preserving mutation (`Argo.toml`, `Argo.lock`, `~/.argo/config.toml`, `<root>/.argo-crates.toml`) belongs strictly to `argo-toml`.
- **Single Dependency Resolution Authority**: All version selection, lockfile reconciliation, source fetching (Path, Git, Registry), and integrity verification belongs strictly to `argo-resolver`. `argo-build` consumes a resolved, locally materialized package graph and never performs network or Git operations directly.

---

## 3. Single-Owner Subsystem Responsibilities

| Subsystem / Crate | Single Owner Of | Explicitly NOT Responsible For |
| :--- | :--- | :--- |
| **`crates/argo-core`** | Filesystem primitives & atomic file commits; generic DAG topo-sort; critical-path parallel thread pool; `ProcessRunner` & POSIX spawn/env/pipe shim; pure C++23 JSON parser; pure C++23 SHA-256; TTY detection & Cargo-style status reporter; zero-dep unit test harness. | Domain semantics (TOML, SemVer, C++ modules, compilers, Git, HTTP). |
| **`crates/argo-toml`** | Practical TOML 1.0 parser (incl. multiline/literal strings, `[[array_of_tables]]`, dotted keys, nested inline tables); comment-preserving line/section editor; typed `Manifest`, `WorkspaceManifest`, `Lockfile`, `GlobalConfig`, and `InstalledRegistry` domain models. | Version constraint solving, filesystem crawling for workspace globs, network/Git operations. |
| **`crates/argo-semver`** | SemVer 2.0 version parsing/ordering, version requirement/range algebra (intersection, union, complement, satisfaction). | Package names, dependency graphs, lockfile I/O. |
| **`crates/argo-resolver`** | Package source abstraction (Path, Git, Registry); Git repository cache manager; Cargo-style Git Index reader/writer (`1/2/3/aa/bb/<name>` JSON Lines + `config.json`); dual-source artifact fetcher (`.tar.gz` + SHA-256 and Git commit); PubGrub dependency solver; `Argo.lock` reconciliation & `--locked`/`--frozen` enforcement; `publish`/`search`/`yank` backend. | C++ compilation, module scanning, `Argo.toml` editing, CLI argument parsing. |
| **`argo-compiler`** *(module group in `argo` or future crate)* | `Toolchain` abstraction (`ClangToolchain`, `GccToolchain`); target triple & wrapper (`sccache`) command synthesis; `std` module global caching; dual-engine C++23 module scanner (fast built-in implementation units + partitions, plus `clang-scan-deps` P1689R5 adapter); `compdb` emission. | Package graph resolution, build script execution, DAG scheduling across packages. |
| **`argo-build`** | Workspace member discovery & filtering (`-p`, `--workspace`); `pkg-config` integration; `build.cpp` compilation, execution, directive ingestion, and incremental rerun caching; unified cross-package build DAG (`compile_workspace_parallel`); multi-target orchestration (`lib`, `bin`, `examples`, `tests`, `benches`); `install` / `uninstall` execution. | Raw TOML/JSON parsing, PubGrub solving, terminal argument parsing. |
| **`argo` (CLI root)** | Subcommand & flag parsing (`std::variant` command algebra); global flags (`--quiet`, `--verbose`, `--locked`, `--frozen`, `--toolchain`, `--target`, `--wrapper`, `-V`/`--version`); top-level command orchestration (`fmt`, `clippy`, `tree`, `add`, `remove`, `update`, `install`, `uninstall`, `publish`, `search`, `yank`, `bench`, etc.). | Compiler flags synthesis, lockfile math, direct subprocess spawning outside service layers. |

---

## 4. Trust Boundaries, Failure Domains & Isolation

Because Tiers 1–3 introduce external inputs (remote Git repositories, Registry indices, downloadable archives, third-party `build.cpp` scripts, and external CLI tools), `argo` partitions execution into distinct trust and failure domains:

1. **Untrusted Data Parsing Domain (`argo-toml`, `argo-core::json`, `argo-semver`)**
   - All parsers operate purely on in-memory `std::string_view`, return `std::expected<T, std::string>`, never throw, and never mutate global or filesystem state.
   - Malformed manifests, lockfiles, P1689R5 JSON, or Registry index lines fail fast with actionable diagnostics before any compiler or network tool runs.

2. **Cache & Artifact Integrity Domain (`argo-resolver`, `argo-core::sha256`, `argo-core::fs`)**
   - Global caches live under `$ARGO_CACHE_DIR` (or `$XDG_CACHE_HOME/argo` / `$HOME/.cache/argo`) segregated by domain: `std/`, `git/`, `registry/index/`, `registry/src/`, `registry/cache/`.
   - All cache writes use **atomic temp-file + rename** so interrupted/parallel builds never observe half-written BMIs, archives, or lockfiles.
   - Registry `.tar.gz` artifacts are verified against their indexed SHA-256 checksum (and `Argo.lock` checksum when locked) before extraction; extraction rejects path traversal (`..` or absolute paths).
   - `--offline` / `--frozen` cleanly fence off all network/Git-fetch operations at the resolver boundary.

3. **External Tooling Domain (`ProcessRunner`)**
   - `clang-format`, `clang-tidy`, `pkg-config`, `git`, `tar`, `curl`, `clang-scan-deps`, `g++`, and `sccache` are optional host tools discovered lazily per command/feature.
   - Missing an optional tool (e.g., `clang-tidy` or `g++`) only fails the command that explicitly invokes it, with a clear installation hint — never breaking unrelated commands like `argo build`.
   - Every invocation passes explicit argv arrays without shell interpolation (via `PosixProcessRunner`), preventing argument injection from untrusted package names, git URLs, or file paths.

4. **Build Script Execution Domain (`build.cpp`)**
   - `build.cpp` executes arbitrary package code (inherent to Cargo's `build.rs` model) compiled by the **host toolchain** with `[build-dependencies]` isolated from runtime `[dependencies]`.
   - Its side effects are confined to its designated `OUT_DIR` (under `target/<profile>/build/<pkg>-<hash>/out`) and structured `argo:` directives emitted on stdout.
   - `build.cpp` stdout is strictly parsed as directives; its stderr flows to diagnostics so warnings/errors never corrupt directive parsing.

5. **Unit Test Isolation Domain**
   - All unit tests inject `FakeProcessRunner` and isolated temporary directories (`ARGO_CACHE_DIR=off` or temp paths), guaranteeing zero network access, zero mutation of `~/.cache/argo` or `~/.argo`, and deterministic execution inside sandboxes.

---

## 5. Architectural Decision Records (ADRs)

### ADR-001: Zero Third-Party C++ Core + `ProcessRunner` Boundary
- **Decision**: Keep `argo`'s own C++23 source tree free of third-party C++ libraries; wrap ecosystem CLIs (`git`, `clang-format`, `clang-tidy`, `pkg-config`, `clang-scan-deps`, `tar`, `curl`, `sccache`, `g++`) behind `ProcessRunner`.
- **Rationale**: Eliminates `-dev` package prerequisites (`libgit2-dev`, `libcurl-dev`, etc.), keeps CMake bootstrap and self-hosting fast (`~4s` cold) and reproducible across distros, and enables 100% mocked unit testing via `FakeProcessRunner`.
- **Trade-off**: Subprocess spawn overhead per external tool call; mitigated by batching (`clang-format`), caching (`.scan_cache`, `pkg-config` per-build cache, Git/Registry local caches), and `posix_spawn` (no `/bin/sh` fork).

### ADR-002: Hybrid Dogfooding via Multi-Package Workspace
- **Decision**: Structure new subsystems along crate boundaries from Slice 14 onward, and physically split `argo` into a multi-package Workspace (`crates/argo-core`, `crates/argo-toml`, `crates/argo-semver`, `crates/argo-resolver`, plus root `argo` binary) in Slice 18. Validate the Registry end-to-end via real local Git Registry publish/consume dogfood tests rather than making `argo`'s own offline self-host depend on a remote network server.
- **Rationale**: Directly exercises `argo`'s Workspace resolver, shared `target/`, and cross-package module DAG on every `argo` build while keeping offline sandbox builds, CMake bootstrap, and `Stage 1 == Stage 2` determinism unconditionally reliable.

### ADR-003: Upfront Data-Format Foundation Before Lockfile & Registry
- **Decision**: Implement practical TOML 1.0 (including `[[array_of_tables]]` and comment-preserving editing), pure C++23 JSON parsing, and pure C++23 SHA-256 **first** (Slice 14), before `Argo.lock`, `clang-scan-deps`, or the Registry.
- **Rationale**: `Argo.lock` (`[[package]]`), multi-target manifests (`[[bin]]`/`[[example]]`/`[[bench]]`), P1689R5 JSON, and Cargo-style JSON Lines Registry indices all share these exact three primitives. Building them first avoids throwaway intermediate formats or format migrations later.

### ADR-004: Unified Source-Agnostic Resolver & Cargo-Parity Lockfile
- **Decision**: Route all dependency kinds (`[dependencies]`, `[dev-dependencies]`, `[build-dependencies]`) and all source kinds (Path, Git, Dual-Source Registry) through a single `argo-resolver` pipeline producing a canonical `Argo.lock`.
- **Rationale**: Guarantees that `argo build`, `argo test`, `argo bench`, `argo tree`, `argo compdb`, `argo clippy`, and `argo install` always observe the exact same resolved dependency graph, eliminating drift between commands.

### ADR-005: Dual-Engine C++23 Module Scanner
- **Decision**: Retain and upgrade the built-in zero-overhead `argo.scanner` (adding `module foo;` implementation units and `foo:part` / `import :part;` partitions) as the default engine; add `clang-scan-deps` (P1689R5 JSON) as an explicit (`[build].scanner = "clang-scan-deps"`) and automatic-fallback engine (triggered when preprocessor conditionals wrap module/import directives). Both engines feed the same `.scan_cache`.
- **Rationale**: Preserves `< 5ms` no-op and zero-subprocess fast path on clean C++23 modules while achieving 100% standard compliance on macro-heavy or conditional-compilation C++ codebases.

### ADR-006: Pure Compiled `build.cpp` (No Declarative Shell Hooks)
- **Decision**: Mirror Cargo's `build.rs` model exclusively via compiled `build.cpp` with `[build-dependencies]` and `argo:` stdout directives; do not add non-standard declarative shell `pre_build` hooks in `Argo.toml`.
- **Rationale**: Keeps build customization portable, strongly typed, dependency-aware, and cleanly cacheable via explicit `rerun-if-changed` / `rerun-if-env-changed` invalidation.

### ADR-007: Explicit Opt-In Compiler Wrapper & Isolated Target Directories
- **Decision**: Support `--toolchain clang|gcc`, `--target <triple>` (isolating artifacts to `target/<triple>/<profile>/` when explicitly targeted while keeping native builds in `target/<profile>/`), and explicit opt-in compiler wrappers (`ARGO_WRAPPER`, `~/.argo/config.toml` `[build].wrapper`, or `--wrapper`). Never auto-enable `sccache`.
- **Rationale**: Matches Cargo's `RUSTC_WRAPPER` contract, protects C++23 module compilation from unconfigured cache-wrapper overhead or BMI incompatibility, and keeps cold benchmarks and self-hosting baselines transparent.

### ADR-008: Dual-Source Git Index Registry (`.tar.gz` Primary + Optional Git Source)
- **Decision**: Adopt Cargo's sharded Git Index layout (`config.json` + `1/2/3/aa/bb/<name>` JSON Lines) supporting immutable SHA-256-verified `.tar.gz` archives as the default `argo publish` artifact (over `file://` or HTTP(S)), while also permitting zero-hosting Git Commit (`git` + `rev`) entries in the index.
- **Rationale**: Matches Cargo's immutability and integrity guarantees for real package distribution while enabling frictionless zero-server Git-only personal registries.

---

## 6. Milestone & Vertical Slice Roadmap

Implementation proceeds in **8 sequential vertical slices** (Slices 14–21). Every slice ships end-to-end with unit + integration tests, zero compiler warnings, CTest (ASan+UBSan), native `argo test`, and `Stage 1 == Stage 2` self-hosting verification:

| Slice | Tier | Focus & Deliverables | Key Prerequisite |
| :--- | :--- | :--- | :--- |
| **Slice 14** | Foundation | **Core Data Formats & Terminal UX**: TOML 1.0 practical upgrade + comment-preserving editor, pure C++23 JSON parser, pure C++23 SHA-256, `ProcessRunner` env/stdin/split-stream extensions, Cargo-style TTY status UI (`--quiet`/`--verbose`), `argo --version`/`-V`. | Current `HEAD` (`371ac97`) |
| **Slice 15** | Tier 1 (Part A) | **Daily Productivity Tools**: `argo fmt [--check]`, `argo clippy` (parallel `clang-tidy` + `compdb`), `argo tree [--modules]`, `[build].pkg_config` (build + `compdb` integration). | Slice 14 |
| **Slice 16** | Tier 1 (Part B) | **Git Dependencies, Lockfile & Package Ops**: `[dependencies]`/`[dev-dependencies]`/`[build-dependencies]` expansion (Path + Git `tag`/`branch`/`rev`), `Argo.lock` + `--locked`/`--frozen`, `argo add`/`remove`/`update`, `argo install` (`--path`/`--git`/`--list`/`.argo-crates.toml`) + `argo uninstall`. | Slices 14–15 |
| **Slice 17** | Tier 2 (Part A) | **Dual-Engine C++23 Modules + Examples & Benches**: Native implementation units (`module foo;`) & partitions (`foo:part` / `import :part;`) in `argo.scanner` + `build.plan`/`engine`, `clang-scan-deps` P1689R5 exact engine + auto-fallback, `examples/*.cpp` (`--example`/`--examples`), `benches/*.cpp` (`argo bench`), `[[bin]]`/`[[example]]`/`[[bench]]` manifest overrides. | Slice 14, 16 |
| **Slice 18** | Tier 2 (Part B) | **Multi-Package Workspace & `argo` Dogfooding Split**: `[workspace]` (`members` globs, `exclude`, `default-members`, `[workspace.dependencies]`, `[workspace.package]`, `-p`/`--workspace`, shared `target/` & `Argo.lock`), plus splitting `argo` itself into `crates/argo-core`, `crates/argo-toml`, `crates/argo-semver`, `crates/argo-resolver`, and root `argo` with CMake & self-host parity. | Slices 16–17 |
| **Slice 19** | Tier 2 (Part C) | **Multi-Toolchain (`GccToolchain`), Cross-Target & `sccache` Wrapper**: GCC 15+ `std.cc` C++23 module toolchain (`--toolchain clang|gcc`), `--target <triple>` artifact isolation, global `~/.argo/config.toml`, explicit opt-in compiler wrapper (`ARGO_WRAPPER` / `--wrapper`). | Slice 18 |
| **Slice 20** | Tier 3 (Part A) | **Compiled Build Scripts (`build.cpp`)**: Host-compiled `build.cpp` with `[build-dependencies]`, `OUT_DIR` & `ARGO_*` env injection, `argo:` stdout directive parser, incremental `rerun-if-changed`/`rerun-if-env-changed` caching, propagation of link/include/define/flag outputs into parent package build & `compdb`. | Slices 18–19 |
| **Slice 21** | Tier 3 (Part B) | **Git Index Registry & PubGrub SemVer 2.0 Solver**: `argo-semver` full SemVer 2.0 range algebra, PubGrub CDCL solver with human-readable conflict traces, Cargo-style Git Index (`1/2/3/aa/bb/<name>` + `config.json`), dual-source `.tar.gz` (SHA-256) & Git commit distribution, `argo publish`/`search`/`yank`, Registry support in `argo add`/`install`/`update`, end-to-end local Registry dogfood suite. | Slices 18, 20 |

---

## 7. Stage 1 Exit Gate Checklist

- [x] Crate/layer topology and strict acyclic dependency direction defined.
- [x] Single-owner responsibilities and explicit non-responsibilities assigned per layer.
- [x] Trust boundaries, isolation domains, and failure containment mapped.
- [x] All irreversible architectural trade-offs documented as ADRs (ADR-001 to ADR-008).
- [x] Vertical slice ordering resolves all cross-tier prerequisites cleanly (Foundation -> Tier 1 -> Tier 2 -> Tier 3).
- [x] Zero stage bleed (no CLI grammar schemas, wire/file layouts, or internal algorithm pseudocode).
