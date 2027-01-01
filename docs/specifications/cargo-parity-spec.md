# Argo Cargo-Parity Specification (Tiers 1–3)

> **Stage 2 — Specification Document (*What*)**  
> **Upstream Gate**: Frozen Stage 1 Architecture ([cargo-parity-architecture.md](../architecture/cargo-parity-architecture.md)).  
> **Scope**: External CLI contracts, file & wire schemas (`Argo.toml`, `Argo.lock`, `~/.argo/config.toml`, `.argo-crates.toml`, `build.cpp` directives, Git Index JSON Lines, P1689R5), caller-first C++23 module API contracts, observable state transitions, error/security invariants, and per-slice verification gates.  
> **Out of Scope**: Internal data structures, step-by-step algorithms (PubGrub CDCL mechanics, CST mutation mechanics, SHA-256 compression, GCC module-mapper internals, DAG scheduling structures), and complexity proofs (deferred to **Stage 3 — Algorithm**).

---

## 1. CLI Contract & Terminal Output

### 1.1 Global Options & Version
- `argo --version` / `argo -V`: prints `argo <version> (<commit-or-build>)` to stdout and exits `0`.
- `argo help [subcommand]` / `argo -h` / `argo --help`: prints usage text and exits `0`.
- Global flags accepted on build/dev commands:
  - `-q` / `--quiet`: suppresses progress/status lines; errors still print to stderr.
  - `-v` / `--verbose`: prints executed subprocess commands and cache/scanner decisions to stderr.
  - `--color <auto|always|never>`: controls ANSI coloring (default `auto`: enabled iff stderr is a TTY and `NO_COLOR` is unset/empty).
  - `--locked`: fails if `Argo.lock` is missing or requires updates relative to `Argo.toml`.
  - `--frozen`: implies `--locked` and `--offline`; fails rather than touching network or modifying `Argo.lock`.
  - `--offline`: forbids all Git fetch/clone and HTTP/Registry network operations; uses local caches only.
  - `--toolchain <clang|gcc>`: selects compiler toolchain (overrides config/env).
  - `--target <triple>`: cross/explicit target triple; isolates outputs under `target/<triple>/<profile>/` (omitted native builds continue using `target/<profile>/`).
  - `--wrapper <cmd>`: explicit compiler wrapper (e.g., `sccache`); overrides `ARGO_WRAPPER` and `~/.argo/config.toml`.
  - `-p <pkg>` / `--package <pkg>` (repeatable) and `--workspace`: selects target workspace member(s).

### 1.2 Cargo-Style Status Output Contract
- Status lines print to **stderr** (preserving stdout cleanly for program output, `argo tree`, `argo search`, `argo install --list`, and `argo --version`).
- Format: right-aligned 12-character bold colored verb + target detail:
  - `Updating` / `Fetching` / `Locking` / `Compiling` / `Checking` / `Running` / `Installing` / `Uninstalling` / `Packaging` / `Uploading` / `Finished` (green/cyan), `Warning` (yellow), `Error` (red).
  - Build completion prints `Finished <profile> [opt/debug summary] target(s) in <X.XX>s`.
- Non-TTY or `--color never` emits plain aligned text without ANSI escape sequences.

### 1.3 Subcommand Contracts (Slices 14–21)

| Subcommand | Synopsis | Observable Behavior & Exit Codes |
| :--- | :--- | :--- |
| **`fmt`** | `argo fmt [--check] [-p <pkg>] [--workspace] [-- <clang-format-args...>]` | Discovers `clang-format-21` then `clang-format`. Collects `.cppm`, `.cpp`, `.cc`, `.cxx`, `.hpp`, `.hh`, `.hxx`, `.h` under `src/`, `tests/`, `examples/`, `benches/`, `include/`, plus root `build.cpp` (for selected package(s)). Default formats in-place (`-i`); `--check` passes `--dry-run --Werror` and exits non-zero if any file needs formatting without modifying files. |
| **`clippy`** | `argo clippy [--release] [-j <N>] [-p <pkg>] [--workspace] [--fix] [-- <clang-tidy-args...>]` | Ensures fresh `compile_commands.json` (with `.pcm` BMIs ready) via `compdb`, then invokes `clang-tidy-21` (fallback `clang-tidy`) in parallel across project translation units. Exits `0` iff all units pass with zero errors (and respects `-- -warnings-as-errors=*`). |
| **`tree`** | `argo tree [--modules] [--depth <N>] [-p <pkg>] [--workspace] [--dev] [--build]` | Prints deterministic ASCII dependency tree (`├──`, `└──`, `│`) to stdout. Default prints package dependencies (`<name> v<ver> (<source>)`, marking repeated subtrees with `(*)`). `--modules` prints the C++23 module import DAG (`std`, external modules, local modules & partitions). |
| **`add`** | `argo add <spec> [--path <dir>] [--git <url> [--tag <t> \| --branch <b> \| --rev <r>]] [--registry <name>] [--dev \| --build] [--rename <alias>] [--dry-run]` | Resolves source metadata (auto-reading `package.name` for `--path` when omitted; querying Registry for latest compatible version when version omitted in `<name>` or `<name>@<req>`), validates the dependency, edits `Argo.toml` preserving comments/formatting, and updates `Argo.lock` (unless `--dry-run`). |
| **`remove`** | `argo remove <name>... [--dev \| --build] [--dry-run]` | Removes named dependency key(s) from `[dependencies]` (or `[dev-dependencies]` / `[build-dependencies]`) in `Argo.toml` preserving comments/formatting, and prunes orphaned entries from `Argo.lock`. Fails if a named dependency does not exist. |
| **`update`** | `argo update [-p <pkg>] [--precise <ver-or-rev>] [--dry-run]` | Re-resolves unlocked versions/revisions from Git/Registry sources within `Argo.toml` constraints and rewrites `Argo.lock`. Fails under `--locked` or `--frozen`. |
| **`build`** | `argo build [--release] [-j <N>] [--bin <name> \| --bins] [--example <name> \| --examples] [--tests] [--benches] [--all-targets] [-p <pkg> \| --workspace]` | Resolves graph + lockfile, executes `build.cpp` (if present), builds requested targets. Default builds lib + bins. |
| **`run`** | `argo run [--release] [-j <N>] [--bin <name> \| --example <name>] [-p <pkg>] [-- <args...>]` | Builds the selected binary or example target and executes it with `<args...>`, propagating its exit code. |
| **`test`** | `argo test [--release] [-j <N>] [-p <pkg> \| --workspace] [filter]` | Includes `[dev-dependencies]`, skips main binary linking unless needed, compiles & runs matching `tests/*.cpp` in parallel with deterministic ordered output. |
| **`bench`** | `argo bench [-j <N>] [-p <pkg> \| --workspace] [filter] [-- <args...>]` | Compiles matching `benches/*.cpp` in **Release** profile (with `[dev-dependencies]`) and executes them sequentially (preventing CPU contention during measurement), forwarding `<args...>`. |
| **`install`** | `argo install [<pkg>[@<ver>]] [--path <dir>] [--git <url> [--tag\|--branch\|--rev]] [--registry <name>] [--root <dir>] [--bin <name>] [-j <N>] [--force] [--list]` | `--list` prints installed packages & binaries from `<root>/.argo-crates.toml`. Otherwise resolves & builds the target package in Release, atomically installs binaries to `<root>/bin/`, and updates `<root>/.argo-crates.toml`. Default `<root>` is `$ARGO_INSTALL_ROOT` or `$HOME/.local`. |
| **`uninstall`** | `argo uninstall <pkg>... [--root <dir>]` | Looks up `<pkg>` in `<root>/.argo-crates.toml`, removes its recorded binary files from `<root>/bin/`, and removes the entry from `.argo-crates.toml`. Fails if `<pkg>` is not tracked. |
| **`publish`** | `argo publish [--registry <name>] [--dry-run] [--allow-dirty] [--no-verify] [-p <pkg>]` | Verifies clean Git status (unless `--allow-dirty`), builds & checks package (unless `--no-verify`), creates deterministic `<name>-<ver>.tar.gz`, computes SHA-256, appends JSON Lines record to target Registry Git index, copies tarball to Registry package store, and commits index update (skipped on `--dry-run`). |
| **`search`** | `argo search <query> [--registry <name>] [--limit <N>]` | Searches non-yanked packages in the Registry index matching `<query>` (case-insensitive substring on name/description) and prints `<name> = "<latest-ver>" # <description>` to stdout. |
| **`yank`** | `argo yank --version <ver> [--undo] [--registry <name>] <pkg>` | Marks (or unmarks with `--undo`) the exact `(pkg, ver)` record's `"yanked"` boolean in the Registry Git index and commits the change. |

---

## 2. File & Protocol Contracts

### 2.1 Practical TOML 1.0 & Comment-Preserving Editor (`argo-toml`)
- **Supported TOML 1.0 syntax**:
  - Comments (`# ...`), bare & quoted keys, dotted keys (`a.b = 1` equivalent to nested tables).
  - Basic strings (`"..."` with full TOML escapes `\b\t\n\f\r\"\\`, `\uXXXX`, `\UXXXXXXXX`), literal strings (`'...'`), multi-line basic strings (`"""..."""` with leading-newline trim and line-ending backslash), multi-line literal strings (`'''...'''`).
  - Integers (decimal with `_` separators, `0x` hex, `0o` octal, `0b` binary), IEEE-754 floats (`1.5`, `1e-3`, `inf`, `nan`), booleans (`true`/`false`).
  - Arrays (heterogeneous or typed, multi-line, trailing commas, inline comments).
  - Inline tables (`{ ... }`, supporting nested inline tables and arrays).
  - Standard tables (`[a.b]`) and **Array of Tables (`[[package]]`, `[[bin]]`, `[[example]]`, `[[bench]]`)**.
- **Comment-Preserving Editor Invariants**:
  - `set_entry(section, key, formatted_value)`: updates an existing key in-place within `[section]` (preserving its trailing `# comment` if any and all surrounding lines/blank lines/comments), or appends to the end of `[section]` if absent, or appends a new `[section]` block at EOF if the section does not exist.
  - `remove_entry(section, key)`: removes only the matching key line (or multi-line entry) while preserving all unrelated comments, blank lines, and sibling entries; returns `false` if absent.
  - Round-trip invariant: parsing edited output always yields a valid `argo::toml::Document` with the exact requested mutation and zero unintended diff on unrelated sections.

### 2.2 `Argo.toml` Manifest Contract

```toml
# Optional workspace root section (may exist alone as a virtual workspace,
# or alongside [package] as a root-package workspace)
[workspace]
members = ["crates/*", "tools/bench-helper"]
exclude = ["crates/experimental"]
default-members = ["crates/argo-cli"]

[workspace.package]
version = "0.2.0"
edition = "23"
description = "Cargo-like C++23 build tool"

[workspace.dependencies]
argo-toml = { path = "crates/argo-toml" }
fmt-mod = "^1.2"

[package]
name = "my-app"
version = "0.1.0"          # or version = { workspace = true }
edition = "23"             # or edition = { workspace = true }
description = "..."        # optional, indexed on publish
build = "build.cpp"        # optional; auto-detected if root build.cpp exists; build = false disables

[build]
flags = ["-Wall", "-Wextra"]
include_dirs = ["include"]
defines = ["ENABLE_FAST=1"]
links = ["m"]
pkg_config = ["zlib", "openssl"]      # Slice 15: resolved via pkg-config --cflags --libs
scanner = "auto"                      # Slice 17: "auto" (default) | "fast" | "clang-scan-deps"

[profile.dev]
opt_level = 0
debug = true
flags = []

[profile.release]
opt_level = 3
debug = false
flags = []

# Optional explicit target overrides (auto-discovery remains default)
[[bin]]
name = "custom-cli"
path = "src/cli_entry.cpp"

[[example]]
name = "demo"
path = "examples/demo.cpp"

[[bench]]
name = "parse_bench"
path = "benches/parse_bench.cpp"

[dependencies]
# 1. Registry shorthand (SemVer 2.0 requirement)
json-mod = "^1.2"
# 2. Registry detailed table
math-mod = { version = "~2.0.1", registry = "my-reg", package = "real-math" }
# 3. Git dependency (mutually exclusive: tag | branch | rev; none defaults to HEAD)
net-mod = { git = "https://example.com/net.git", tag = "v0.4.0" }
# 4. Local path dependency
local-util = { path = "../local-util" }
# 5. Workspace-inherited dependency
argo-toml = { workspace = true }

[dev-dependencies]
# Visible only to tests/ and benches/ (never leaked to dependents or lib/bin)

[build-dependencies]
# Visible only when compiling build.cpp (compiled with host toolchain)

[registries.my-reg]
index = "file:///path/to/registry/index"
```

- **Validation Rules**:
  - A manifest must contain at least one of `[package]` or `[workspace]`.
  - Git dependency must specify at most one of `tag`, `branch`, `rev`.
  - `workspace = true` is valid only inside a workspace member whose root `[workspace.dependencies]` (or `[workspace.package]`) defines the inherited entry.
  - `[build].scanner` accepts only `"auto"`, `"fast"`, or `"clang-scan-deps"`.

### 2.3 `Argo.lock` Contract & Lockfile State Machine
- Located at the **workspace root** (or package root for standalone packages).
- Schema:
  ```toml
  # This file is automatically @generated by Argo.
  # It is not intended for manual editing.
  version = 1

  [[package]]
  name = "foo"
  version = "1.2.3"
  source = "registry+file:///abs/or/url/index"   # or "git+https://...#<40-char-sha>", omitted for local path
  checksum = "sha256:<64-lowercase-hex>"         # required for registry .tar.gz sources
  dependencies = [
      "bar 0.4.1",
      "baz 2.0.0 (git+https://...#<sha>)",
  ]
  ```
- **Determinism Invariant**: `[[package]]` entries are sorted lexicographically by `(name, version, source)`, and each `dependencies` array is sorted lexicographically. Identical inputs always serialize byte-identically.
- **State Machine**:
  - **Normal mode**: If `Argo.lock` exists and satisfies all `Argo.toml` constraints, locked versions/revs are preserved; missing/changed entries trigger minimal resolution and atomic rewrite of `Argo.lock`.
  - **`--locked`**: If `Argo.lock` is missing OR the newly serialized lockfile differs from on-disk `Argo.lock`, abort with an actionable error without modifying `Argo.lock`.
  - **`--frozen`**: Same as `--locked` PLUS forbids all network/Git-fetch calls.

### 2.4 Global User Config (`~/.argo/config.toml`) & Installed Registry (`.argo-crates.toml`)
- Config search precedence (highest first): CLI flags → Environment variables (`ARGO_TOOLCHAIN`, `ARGO_WRAPPER`, `ARGO_TARGET`, `ARGO_CACHE_DIR`, `ARGO_HOME`, `ARGO_INSTALL_ROOT`) → `<workspace>/.argo/config.toml` → `$ARGO_HOME/config.toml` (default `~/.argo/config.toml`) → built-in defaults.
- `~/.argo/config.toml` schema:
  ```toml
  [build]
  toolchain = "clang"        # "clang" | "gcc"
  wrapper = "sccache"        # optional explicit compiler wrapper
  jobs = 8                   # optional default parallelism

  [registries]
  default = "local"

  [registries.local]
  index = "file:///path/to/local-registry/index"
  ```
- `<root>/.argo-crates.toml` schema:
  ```toml
  version = 1

  [[installs]]
  name = "argo"
  version = "0.2.0"
  source = "path+/path/to/projects/argo"   # or "git+...#<sha>" or "registry+..."
  bins = ["argo"]
  ```

### 2.5 Build Script (`build.cpp`) Contract
- **Discovery**: Auto-enabled if `<pkg_root>/build.cpp` exists unless `[package].build = false`; custom path allowed via `[package].build = "scripts/gen.cpp"`.
- **Compilation**: Compiled with the **host toolchain** (even under `--target <triple>`), importing `std` and any `[build-dependencies]` modules/archives, into `target/<profile>/build/<pkg>-<hash>/build_script`.
- **Injected Environment Variables**:
  - `OUT_DIR`: package-private writable output directory (`target/<profile>/build/<pkg>-<hash>/out`), created before execution.
  - `ARGO_MANIFEST_DIR`: absolute path to `<pkg_root>`.
  - `ARGO_PKG_NAME`, `ARGO_PKG_VERSION`: package metadata.
  - `ARGO_PROFILE`: `"debug"` or `"release"`.
  - `ARGO_OPT_LEVEL`: `"0"`..`"3"`; `ARGO_DEBUG`: `"true"` or `"false"`.
  - `ARGO_TARGET`: target triple (or host triple if native).
  - `ARGO_TOOLCHAIN`: `"clang"` or `"gcc"`.
- **Stdout Directive Protocol** (one directive per line; lines not starting with `argo:` are ignored; unknown `argo:` directives emit a warning):
  - `argo:rerun-if-changed=<path>` (relative paths resolved against `ARGO_MANIFEST_DIR`)
  - `argo:rerun-if-env-changed=<VAR>`
  - `argo:include-dir=<path>` (adds `-I<path>` to package & `compdb`)
  - `argo:link-search=[native=]<path>` (adds `-L<path>`)
  - `argo:link-lib=[static=|dylib=]<name>` (adds `-l<name>` or static link flag)
  - `argo:define=<KEY[=VAL]>` (adds `-D<KEY[=VAL]>`)
  - `argo:flag=<compiler-flag>` (appends raw compiler flag)
  - `argo:warning=<message>` (printed as a Cargo-style warning to stderr)
- **Incremental Invalidation Contract**:
  - If no `rerun-if-*` directive was emitted, the script re-runs whenever `build.cpp`, `Argo.toml`, or any file in the package directory changes.
  - If one or more `rerun-if-changed` / `rerun-if-env-changed` directives were emitted, the script re-runs **only** when `build.cpp` itself, any listed path's `(mtime, size)` (or existence), or any listed env var's value changes.

### 2.6 Dual-Engine C++23 Module Scanning Contract
- **Supported C++23 Module Forms**:
  - Primary Module Interface Unit: `export module foo.bar;`
  - Module Implementation Unit: `module foo.bar;` (implicitly depends on `foo.bar`'s BMI; produces `.o` only, no `.pcm`)
  - Interface Module Partition: `export module foo.bar:part;` (produces BMI for `foo.bar:part`; re-exported via `export import :part;` inside `foo.bar`)
  - Internal Module Partition: `module foo.bar:impl_part;` (produces BMI for `foo.bar:impl_part`; imported via `import :impl_part;` inside `foo.bar` units)
  - Partition Import Shorthand: `[export] import :part;` automatically resolves to `<current_primary_module>:part`.
- **Engine Selection (`[build].scanner`)**:
  - `"fast"`: Always uses built-in `argo.scanner`.
  - `"clang-scan-deps"`: Always invokes `clang-scan-deps-21 -format=p1689` (requires Clang toolchain).
  - `"auto"` *(default)*: Uses built-in `argo.scanner`; automatically delegates an individual file to `clang-scan-deps` P1689R5 iff the file contains preprocessor conditionals (`#if`, `#ifdef`, `#ifndef`, `#elif`) before/around `module`/`import` statements AND `clang-scan-deps` is available (otherwise warns and falls back to fast scan).
- **Cache Invariant**: Results from both engines persist in `.scan_cache` keyed by `(path, mtime_ns, size, scanner_mode, defines_fingerprint)` so subsequent no-op builds stay `< 5ms`.

### 2.7 Git Index Registry Protocol Contract
- **Index Repository Layout** (valid Git repository, accessed via local path / `file://` / `https://` / `ssh://`):
  - Root `config.json`:
    ```json
    {
      "dl": "file:///path/to/registry/packages/{crate}-{version}.tar.gz",
      "api": "file:///path/to/registry"
    }
    ```
    (`{crate}` and `{version}` are template placeholders; `dl` is optional for pure-Git registries.)
  - Sharded package metadata paths (all lowercase package name `n`):
    - `len(n) == 1`: `1/<n>`
    - `len(n) == 2`: `2/<n>`
    - `len(n) == 3`: `3/<n[0]>/<n>`
    - `len(n) >= 4`: `<n[0..2]>/<n[2..4]>/<n>`
- **JSON Lines Entry Schema** (one compact JSON object per published version line):
  ```json
  {
    "name": "argo-semver",
    "vers": "0.1.0",
    "description": "SemVer 2.0 parser and range algebra",
    "deps": [
      {"name": "argo-core", "req": "^0.1.0", "kind": "normal", "package": null}
    ],
    "cksum": "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
    "source": {"type": "tarball"},
    "yanked": false
  }
  ```
  - Alternate Git source entry: `"source": {"type": "git", "url": "https://...", "rev": "<40-char-sha>"}` (with `"cksum"` optional or verifying archived tree).
  - `kind` values: `"normal"`, `"dev"`, `"build"`.
- **Yank Invariant**: Yanked versions are excluded from fresh resolution, **except** when already pinned in `Argo.lock` (so existing locked builds keep working).

---

## 3. Caller-First Public Module API Contracts

Every public function returns `std::expected<T, std::string>` on fallible operations, never throws across module boundaries, and accepts injected dependencies (`ProcessRunner&`, `Toolchain&`) for 100% deterministic unit testing:

| Module | Key Public Types & Functions |
| :--- | :--- |
| **`argo.json`** (`argo-core`) | `JsonValue` (`null`, `bool`, `int64`, `double`, `string`, `array`, `object`), `parse_json(string_view) -> expected<JsonValue, string>`, `serialize_json(const JsonValue&, bool pretty = false) -> string`. |
| **`argo.sha256`** (`argo-core`) | `Sha256Hasher` (`update(span<const byte>)`, `finalize_hex() -> string`), `sha256_hex(string_view) -> string`, `sha256_file(const path&) -> expected<string, string>`. |
| **`argo.ui`** (`argo-core`) | `ColorMode` (`Auto`, `Always`, `Never`), `Verbosity` (`Quiet`, `Normal`, `Verbose`), `Reporter` (`status(verb, msg)`, `warning(msg)`, `error(msg)`, `command(args)`), `is_stderr_tty() noexcept -> bool`. |
| **`argo.process`** (`argo-core`) | Extends `CommandSpec` with `env_overrides` (`map<string, string>`), `capture_stderr_separately` (yielding `ProcessResult::stdout_output` + `stderr_output` alongside combined `output`). |
| **`argo.toml`** (`argo-toml`) | Extends `Value` with `double`, `Array`, `TableArray` (`vector<Table>`), nested `Table`; adds `Editor` (`set_entry`, `remove_entry`, `render() -> string`). |
| **`argo.manifest`** (`argo-toml`) | `WorkspaceConfig`, `TargetSpec`, `DependencySpec` (variant of `PathDep`, `GitDep`, `RegistryDep`, `WorkspaceDep`), `Lockfile` (`parse_lockfile`, `serialize_lockfile`), `GlobalConfig` (`load_global_config`), `InstalledManifest`. |
| **`argo.semver`** (`argo-semver`) | `Version` (`major`, `minor`, `patch`, `pre`, `build`, `<=>`), `VersionReq` (`parse_version_req`, `matches(const Version&)`), `VersionSet` (`empty`, `any`, `singleton`, `range`, `union_with`, `intersect`, `complement`, `contains`). |
| **`argo.resolver`** (`argo-resolver`) | `PackageId`, `DependencyProvider` (abstract interface for unit-testable PubGrub), `solve_pubgrub(root, provider) -> expected<Resolution, ResolveError>` (with human-readable derivation trace), `SourceManager` (`fetch_git`, `fetch_registry_index`, `fetch_registry_pkg`, `publish_pkg`, `search_pkg`, `yank_pkg`), `resolve_workspace(...)`. |
| **`argo.scanner`** (`argo-compiler`) | Extends `ModuleDeps` with `partition_name`, `is_interface_partition`, `has_conditional_directives`; adds `scan_with_clang_scan_deps(...)`. |
| **`argo.toolchain`** (`argo-compiler`) | Adds `GccConfig`, `discover_gcc_config()`, `GccToolchain`, `CompileOptions::target_triple`, `CompileOptions::wrapper`, `Toolchain::compile_module_impl(...)`, `Toolchain::module_extension()`. |
| **`argo.build`** (`argo-build`) | Adds `resolve_pkg_config(...)`, `run_build_script(...)`, `load_workspace(...)`, `run_fmt(...)`, `run_clippy(...)`, `render_tree(...)`, `bench_project(...)`, `uninstall_project(...)`. |

---

## 4. Security, Integrity & Failure Semantics

1. **Zero Shell Injection**: All `git`, `tar`, `curl`, `pkg-config`, `clang-format`, `clang-tidy`, `clang-scan-deps`, compiler, and `build.cpp` invocations use `PosixProcessRunner` with explicit `argv` vectors — never string-concatenated `/bin/sh -c` commands.
2. **Archive Extraction Safety**: Before extracting any `.tar.gz`, `argo` validates the tar entry listing (`tar -tzf`) and rejects any entry containing absolute paths (`/`), `..` path segments, or symlinks pointing outside the extraction directory.
3. **Checksum Enforcement**: Downloading or reusing a cached Registry `.tar.gz` MUST verify `sha256_file(archive) == expected_cksum`; mismatch immediately aborts the build and refuses extraction.
4. **Atomic Persistence**: `Argo.toml` edits, `Argo.lock`, `.argo-crates.toml`, `.scan_cache`, `compile_commands.json`, and cached BMIs/archives always write to a sibling `.tmp.<pid>` file and atomically rename into place.
5. **Strict Error Diagnostics**: Every failure surfaces the exact layer and context (e.g., `Argo.toml` line number, PubGrub conflict derivation chain, failing `build.cpp` exit code + stderr, missing host tool with install suggestion).

---

## 5. Verification & Acceptance Gates (Per Slice)

Every slice (Slices 14–21) MUST pass all of the following gates before committing:
1. **Strict Compiler Hygiene**: 0 warnings under `-Wall -Wextra -Wpedantic -Wconversion -Wshadow -Werror=return-type`; formatted with `clang-format-21`.
2. **Unit & Adversarial Tests (CTest Debug ASan+UBSan)**:
   - Positive, boundary, and negative/adversarial tests (malformed TOML/JSON, path-traversal tarballs, corrupted SHA-256, dependency cycles, PubGrub unsatisfiable diamonds, `--locked`/`--frozen` violations, `build.cpp` non-zero exits, missing tools).
3. **Native `argo test`**: All suites green under native self-built `argo`.
4. **Self-Hosting Bit-for-Bit Determinism**: `Stage 1 (16T) == Stage 2 (16T) == Stage 2 (-j 1)` SHA-256 identical on `argo` itself (including after Slice 18 Workspace split!).
5. **Pareto Non-Regression Check**: No-op build/scan stays `< 5ms` and warm incremental builds preserve Slice 13 Early-Cutoff speedups.
6. **Documentation Parity**: Architecture, specification, and algorithm documents remain synchronized with shipped behavior.

---

## 6. Stage 2 Exit Gate Checklist

- [x] Every subcommand, global option, flag, and exit behavior specified across Tiers 1–3.
- [x] Every file & wire format schema specified (`Argo.toml`, `Argo.lock`, `~/.argo/config.toml`, `.argo-crates.toml`, `build.cpp` directives, P1689R5, Git Index JSON Lines).
- [x] Caller-first C++23 module API surfaces defined across all crates/layers.
- [x] Security, integrity, lockfile state-machine, and error invariants explicitly defined.
- [x] Per-slice acceptance & verification gates defined.
- [x] Zero stage bleed (internal algorithms, PubGrub CDCL derivation rules, CST internals, SHA-256 block math, and GCC module-mapper mechanics deferred to Stage 3).
