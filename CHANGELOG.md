# Changelog

All notable changes to this project will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [0.1.0] - 2027-01-01

Initial open-source release of **Argo**, a Cargo-inspired C++23 module build system and package manager written in pure C++23 modules (`import std;`) with zero third-party C++ runtime dependencies.

### Architecture & Workspace
- Self-hosted 5-crate C++23 module workspace (`argo-core`, `argo-toml`, `argo-semver`, `argo-resolver`, and root `argo` CLI) with strict acyclic layering and deterministic self-hosting builds.
- Pure C++23 implementations of practical TOML 1.0 + comment-preserving editor, RFC 8259 JSON parser/serializer, FIPS 180-4 SHA-256 streaming hasher, SemVer 2.0 interval algebra, POSIX `posix_spawn` dual-pipe runner, and Linux `inotify` watcher.

### C++23 Build Engine & Toolchains
- First-class C++23 primary module interface units, module implementation units (`module foo;`), and interface/internal module partitions (`foo:part` / `import :part;`).
- Dual toolchain support: `clang++` + `libc++` (`std.cppm`, primary) and `g++ 15+` + `libstdc++` (`bits/std.cc` via P1184 module mapper), with `--target <triple>` isolation and opt-in compiler wrappers (`--wrapper` / `ARGO_WRAPPER`).
- Global `std.pcm` / `std.gcm` caching, Early-Cutoff BMI restat, unified cross-package parallel DAG execution, and dual-engine module scanning (fast built-in scanner + automatic `clang-scan-deps` P1689R5 fallback).
- Opt-in native module-aware Content-Addressed Storage (`--cas` / `ARGO_CAS=1`) with SHA-256 action keys, `-MMD -MF` header depfile tracking, atomic blob-first commits, and LRU eviction.
- Whole-program optimization support: Thin/Fat LTO (`[profile.*].lto`) and two-phase PGO (`--pgo-generate` / `--pgo-use` with cached `llvm-profdata` merging).
- Mixed `.c` C17 translation units, `[lib] crate-type = ["lib", "staticlib", "cdylib"]` with `-fPIC` isolation, and compiled `build.cpp` build scripts with the built-in zero-dependency `argo.cc` (`Build` & `CMakeBuild`) helper module.

### Dependency Resolution & Package Ecosystem
- PubGrub CDCL dependency solver with human-readable conflict derivation traces and additive Cargo `[features]` unification (`-DARGO_FEATURE_*` macros + P1689R5 integration).
- Deterministic `Argo.lock` generation and enforcement (`--locked`, `--frozen`, `--offline`).
- Sharded Git Index and Cargo-compatible Sparse HTTP/File (`sparse+`) registries with conditional `ETag`/`304` local caching and SHA-256 + path-traversal verified `.tar.gz` extraction.
- Shallow Git dependencies, path dependencies, **bare Git/Path dependencies without `Argo.toml`** (`include_dirs`, `sources`, `defines`, `flags`, `links`, `link_dirs`, `link_flags`, `rpath`), built-in Top-30+ C++ library catalog waterfall with dynamic Git tag resolution, plus `pkg-config` and `xrepo` bridges.

### CLI & Integrated Developer Tooling
- **33 built-in subcommands** plus `$PATH` `argo-<name>` external plugin discovery:
  `new`, `init`, `build` (with `--timings` inline-SVG HTML & JSON reports), `run`, `check`, `clean`, `test`, `bench`, `fuzz`, `irim`, `fmt`, `clippy`, `fix`, `watch`, `doc`, `tree`, `deny`, `add`, `remove`, `update`, `fetch`, `publish`, `search`, `yank`, `metadata`, `ide`, `compdb`, `doctor`, `install`, `uninstall`, `completions`, `version`, `help`.
- Built-in libFuzzer + ASan + UBSan workflow (`argo fuzz`) and strict ASan/UBSan + TSan memory-safety runner (`argo irim`).
- One-command IDE integration (`argo ide`) for `clangd`, Zed, VS Code, and Neovim, plus `compile_commands.json` generation (`argo compdb`) and static HTML module documentation (`argo doc`).

### Verification Suite
- **54 CTest unit and end-to-end test targets** verified under Debug **ASan + UBSan**, **TSan**, and **MSan** (`MemoryWithOrigins` with MSan-instrumented `libc++`/`libc++abi`).
- **6 libFuzzer harnesses** covering core untrusted input parsers: `fuzz_toml`, `fuzz_manifest`, `fuzz_json`, `fuzz_scanner`, `fuzz_semver`, and `fuzz_parsers`.
