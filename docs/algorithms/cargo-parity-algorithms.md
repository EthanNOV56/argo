# Argo Cargo-Parity Algorithms & Mechanisms (Tiers 1–3)

> **Stage 3 — Algorithm Document (*How*)**  
> **Upstream Gates**: Frozen Stage 1 Architecture ([cargo-parity-architecture.md](../architecture/cargo-parity-architecture.md)) and Stage 2 Specification ([cargo-parity-spec.md](../specifications/cargo-parity-spec.md)).  
> **Scope**: Concrete data structures, on-disk cache layouts, exact algorithms, complexity bounds, concurrency safety, and independent reference-oracle verification strategies for Slices 14–21.

---

## 1. Pure C++23 SHA-256 Streaming Engine (`argo.sha256`)

### Data Structure
```cpp
class Sha256Hasher {
    std::array<std::uint32_t, 8> state_;   // FIPS 180-4 IVs H0..H7
    std::array<std::uint8_t, 64> block_;   // partial 512-bit block buffer
    std::size_t block_len_ = 0;
    std::uint64_t total_bits_ = 0;
};
```

### Algorithm (`compress_block` + `finalize`)
1. `update(span<const std::byte> data)`:
   - Feeds incoming bytes into `block_`; whenever `block_len_ == 64`, invokes `compress_block(block_)` and resets `block_len_ = 0`, accumulating `total_bits_ += 512`.
2. `compress_block(const uint8_t[64])`:
   - Decodes 16 big-endian `uint32_t` words $W[0..15]$.
   - Expands $W[16..63]$ via $W[t] = \sigma_1(W[t-2]) + W[t-7] + \sigma_0(W[t-15]) + W[t-16]$ where $\sigma_0(x) = \text{rotr}(x,7) \oplus \text{rotr}(x,18) \oplus (x \gg 3)$ and $\sigma_1(x) = \text{rotr}(x,17) \oplus \text{rotr}(x,19) \oplus (x \gg 10)$ using C++23 `std::rotr`.
   - Runs 64 compression rounds with standard $K[0..63]$, $\Sigma_0$, $\Sigma_1$, $\text{Ch}$, $\text{Maj}$, adding $(a..h)$ back into `state_[0..7]`.
3. `finalize_hex()`:
   - Appends `0x80`, zero-pads until `block_len_ == 56` (compressing an extra block if `block_len_ > 56`), writes 64-bit big-endian `total_bits_` in bytes `56..63`, compresses final block, and formats `state_[0..7]` as 64 lowercase hex chars.
4. `sha256_file(path)`: streams in 64 KiB stack buffers (`O(N)` time, `O(1)` memory).

### Reference Oracle
- Verified against official NIST FIPS 180-4 vectors (`""`, `"abc"`, 448-bit / 896-bit boundary strings, `1'000'000` `'a'`s) and cross-checked against host `sha256sum` in integration tests.

---

## 2. Recursive-Descent JSON Parser (`argo.json`)

### Data Structure
```cpp
struct JsonValue {
    using Array = std::vector<JsonValue>;
    using Object = std::map<std::string, JsonValue, std::less<>>;
    std::variant<std::nullptr_t, bool, std::int64_t, double, std::string, Array, Object> data;
};
```

### Algorithm
- Single-pass cursor `(src, pos, line, depth)` with strict `depth <= 128` recursion cap (preventing stack overflow on malicious deeply-nested inputs).
- String decoding handles `\" \\ \/ \b \f \n \r \t` and `\uXXXX` (including UTF-16 high/low surrogate pair `\uD800..\uDBFF` + `\uDC00..\uDFFF` → 4-byte UTF-8 encoding).
- Number parsing uses `std::from_chars`: integer path when no `.`, `e`, `E` is present (falling back to `double` on `int64_t` overflow); floating-point path otherwise.
- Serializer iterates `Object` in `std::map` sorted key order → 100% deterministic JSON output (essential for Registry JSON Lines).
- **Complexity**: $O(N)$ parsing, $O(N)$ serialization (plus $O(K \log K)$ map insertion per object).

---

## 3. Practical TOML 1.0 Parser & Comment-Preserving Editor (`argo.toml`)

### 3.1 Extended TOML 1.0 Data Model
- `Value` becomes recursive via an indirected `std::unique_ptr` / `std::vector` container:
  - `std::string`, `std::int64_t`, `double`, `bool`, `Array` (`std::vector<Value>`), `Table` (`std::map<std::string, Value, std::less<>>`), `TableArray` (`std::vector<Table>`).
- **Key Parsing & Table Navigation**:
  - Dotted keys (`a.b.c = 1`) walk/create intermediate implicit tables along `a -> b` and assign `c`.
  - `[a.b]` sets current active table cursor to `root["a"]["b"]` (if an ancestor is a `TableArray`, navigates into its **last** element `back()`, matching TOML 1.0 spec!).
  - `[[a.b]]` ensures `a.b` is a `TableArray`, appends a fresh `Table{}`, and sets current active cursor to `back()`.
- **Multi-Line & Multi-Base Lexing**:
  - `"""..."""`: strips a single immediate newline after opening `"""`; trims backslash-newline + following whitespace (`\\\n   `); handles up to two adjacent `"` inside content before closing `"""`.
  - `'''...'''`: raw literal string, strips immediate opening newline, zero escape processing.
  - Integers: strips `_` separators (validating no leading/trailing/consecutive `_`), supports `0x` (base 16), `0o` (base 8), `0b` (base 2) via `std::from_chars`.
  - Multi-line arrays `[ ... ]`: skips newlines and `# ...` comments between elements and permits trailing commas.

### 3.2 Comment-Preserving Line-Span Editor Algorithm
To guarantee zero unintended diffs on hand-written `Argo.toml` files without building a heavyweight full lossless AST:

1. **Line Tokenization with Multiline State Tracking**:
   - Split raw text into `std::vector<std::string> lines` preserving original line endings (`\n` vs `\r\n`).
   - Walk lines maintaining parser state: `in_multiline_basic`, `in_multiline_literal`, `bracket_depth` (for multi-line arrays), and `current_section` (normalized header name, e.g., `"dependencies"`, `"dev-dependencies"`).
   - A line outside multiline strings and with `bracket_depth == 0` whose trimmed prefix is `[section]` (not `[[...]]`) opens a new `SectionSpan{name, header_line, end_line}`.
   - Inside a `SectionSpan`, each top-level assignment records `KeySpan{key, start_line, end_line, trailing_comment}` where `end_line` spans any multi-line array or multiline string value belonging to that key.
2. **`set_entry(section, key, formatted_value)`**:
   - **Case A (Section & key exist)**: Replace `lines[start_line .. end_line]` with single line `key + " = " + formatted_value + trailing_comment` (preserving indentation and original `# comment`).
   - **Case B (Section exists, key absent)**: Find insertion point = last non-blank, non-trailing-comment line inside `SectionSpan` + 1; insert `key + " = " + formatted_value`.
   - **Case C (Section absent)**: Append blank separator line (if file non-empty and last line non-blank), `[section]`, and `key + " = " + formatted_value` at EOF.
3. **`remove_entry(section, key)`**:
   - Locate `KeySpan` inside `SectionSpan`; erase `lines[start_line .. end_line]`. Never touches comments on adjacent lines or other sections.
4. **Validation Guard**: Before writing to disk, re-parse `render()` via `argo::toml::parse`; abort if invalid (defense-in-depth).
- **Complexity**: $O(L)$ where $L$ is the file length.

---

## 4. SemVer 2.0 `VersionSet` Disjoint-Interval Algebra (`argo.semver`)

### Data Structures
```cpp
struct PreId {
    bool is_numeric = false;
    std::uint64_t num = 0;
    std::string text;
    auto operator<=>(const PreId&) const noexcept; // numeric < alphanumeric per SemVer 2.0 §11
};

struct Version {
    std::uint64_t major = 0, minor = 0, patch = 0;
    std::vector<PreId> pre;      // empty > non-empty per SemVer 2.0 §11.3
    std::string build;           // ignored in precedence comparison
};

enum class BoundKind { Unbounded, Included, Excluded };
struct Bound { BoundKind kind = BoundKind::Unbounded; Version ver; };
struct Interval { Bound lo; Bound hi; }; // invariant: lo <= hi, non-empty

// Canonical normalized union of sorted, disjoint, non-adjacent intervals:
struct VersionSet { std::vector<Interval> intervals; };
```

### Comparator Desugaring (SemVer 2.0 / Cargo Semantics)
- **`^X.Y.Z`** (caret):
  - `X > 0`: `[X.Y.Z, (X+1).0.0-0)` (where `-0` is the lowest possible pre-release so `(X+1).0.0-alpha` is excluded!).
  - `X == 0, Y > 0`: `[0.Y.Z, 0.(Y+1).0-0)`.
  - `X == 0, Y == 0`: `[0.0.Z, 0.0.(Z+1)-0)`.
- **`~X.Y.Z`** (tilde): `[X.Y.Z, X.(Y+1).0-0)`; `~X.Y` → `[X.Y.0, X.(Y+1).0-0)`; `~X` → `[X.0.0, (X+1).0.0-0)`.
- **`*` / `X.*` / `X.Y.*`**: full range / `[X.0.0, (X+1).0.0-0)` / `[X.Y.0, X.(Y+1).0-0)`.
- **Comma-separated comparators** (`>=1.2, <2.0`): `intersect` of each comparator's `VersionSet`.
- **Pre-release rule**: A comparator without a pre-release tag only matches a pre-release version if the version's `(major, minor, patch)` equals a comparator's `(major, minor, patch)` that explicitly carries a pre-release tag (matching Cargo/semver crate).

### Set Operations ($O(|A| + |B|)$ Two-Pointer Merge)
- `intersect(A, B)`: two-pointer sweep emitting `[max_lo(a.lo, b.lo), min_hi(a.hi, b.hi)]` when non-empty.
- `complement(A)`: linear scan emitting gaps between consecutive intervals (flipping `Included <-> Excluded` at interior endpoints).
- `union_with(A, B)`: merge sorted intervals, coalescing overlapping or touching endpoints (e.g., `Included(v)` next to `Excluded(v)`).
- `is_subset_of(A, B)`: equivalent to `intersect(A, complement(B)).is_empty()`.
- `contains(v)`: binary search (`std::lower_bound`) in $O(\log |A|)$.

---

## 5. PubGrub CDCL Dependency Solver (`argo.resolver`)

### Core Data Structures
```cpp
struct Term {
    std::string package;
    VersionSet range;
    bool positive = true; // true: package ∈ range; false: package ∉ range
};

struct Incompatibility {
    std::vector<Term> terms; // at most one term per package name (normalized)
    Cause cause;             // Root | Dependency(pkg, range) | NoVersions | Unavailable | Derived{id1, id2}
};

struct Assignment {
    Term term;
    std::size_t decision_level = 0;
    std::optional<std::size_t> cause_id; // nullopt => Decision; value => Derivation from Incompatibility
};
```
- `PartialSolution` maintains:
  - `std::vector<Assignment> trail;`
  - `std::map<std::string, Term> package_state;` (intersection of all assigned terms for each package, plus `is_decided` bool and `decision_level`)
  - `std::size_t current_level = 0;`
- `IncompatibilityStore` maintains `std::vector<Incompatibility> inc` plus an inverted index `by_pkg[pkg] -> vector<size_t>` so unit propagation only inspects incompatibilities mentioning recently updated packages.

### Algorithm (`solve_pubgrub`)
1. **Init**: Add root incompatibility `{ Term{root_pkg, singleton(root_ver), false} }` (`Cause::Root`). Set `next = root_pkg`.
2. **Main Loop**:
   - **Phase A — Unit Propagation (`propagate(next)`)**:
     - Queue `changed = {next}`. While `!changed.empty()`:
       - Pop `p`; iterate `id` in `by_pkg[p]`:
       - Evaluate relation of `PartialSolution` against `inc[id]`:
         - **Satisfied** (conflict! every term in `inc[id]` is satisfied by `PartialSolution`): run **Phase B — Conflict Resolution (`resolve_conflict(id)`)**. If root incompatibility is derived (`terms.empty()` or single `{root, positive}`), return `ResolveError` with formatted derivation trace! Otherwise learn the derived incompatibility, backtrack `PartialSolution` to the second-highest decision level among its terms, and continue propagating the newly derived unit term.
         - **AlmostSatisfied** (all terms except one term `T` are satisfied): derive `negate(T)` with `cause_id = id`, push onto `trail`, update `package_state[T.package]`, push `T.package` to `changed`.
   - **Phase B — Conflict Resolution (`resolve_conflict(incomp_id)`)**:
     - Let `current = inc[incomp_id]`.
     - While `current` is not a root conflict AND has either `> 1` term at `current_level` OR the sole term at `current_level` is a derivation (not a decision):
       - Find the **most recent** assignment `A` in `trail` whose package appears in `current` with a satisfied term `T`.
       - Let `prior = inc[*A.cause_id]` (guaranteed to exist when not at decision).
       - **Resolve** `current` and `prior` over `A.term.package`: merge all other terms (intersecting terms on the same package); for `A.term.package`, if `A` did not fully satisfy `T` alone, keep the difference `T \ A`.
       - Store new derived incompatibility `Derived{current_id, prior_id}` and set `current` to it.
     - Compute `backtrack_level` = highest decision level among terms in `current` strictly less than `current_level` (or `0` if none). Backtrack `trail` to `backtrack_level`, re-index `package_state`, and return `current_id`.
   - **Phase C — Decision Making (`choose_next_package()`)**:
     - Among all packages in `package_state` that have a **positive** range and are **not yet decided**:
       - If none exist → **SOLVED!** Return the decided `{pkg -> Version}` map!
       - Pick the package `p` with the **fewest available non-yanked versions** matching its positive range (MRV heuristic; deterministic lexicographic tie-break by package name).
       - Query `DependencyProvider::available_versions(p, locked_hint)`:
         - **Lockfile preference**: If `Argo.lock` pins a version `v_lock` that satisfies `package_state[p].range` (even if yanked!), select `v_lock`.
         - Otherwise select the **highest** non-yanked version `v` in `package_state[p].range`.
         - If no version matches → add incompatibility `{ Term{p, package_state[p].range, true} }` (`Cause::NoVersions`) and loop to propagate.
         - Otherwise query `p@v`'s dependencies: for each dep `(d, req)`, add dependency incompatibility `{ Term{p, singleton(v), true}, Term{d, req, false} }` (`Cause::Dependency`).
         - If no dep immediately conflicts with `p@v`, increment `current_level`, push Decision `{p, singleton(v), true}`, and set `next = p`.

### Human-Readable Conflict Trace Formatter
- Traverses the `Derived{c1, c2}` DAG starting from the root conflict incompatibility:
  - Leaf incompatibilities render directly (e.g., `"foo 1.2.0 depends on bar ^2.0"`, `"no versions of bar match ^2.0"`).
  - Internal derivations with out-degree `> 1` receive numbered references `(1)`, `(2)` so shared sub-proofs are never exponentially duplicated.

### Complexity & Reference Oracle
- Typical graphs solve in $O(P \cdot V)$ with CDCL backjumping pruning exponential thrashing.
- **Independent Reference Oracle**: Unit test suite includes a ~40-line brute-force recursive backtracking solver on synthetic random graphs ($P \le 7$, $V \le 4$ versions/pkg, diamonds, cycles, yanked versions, lockfile hints), verifying that PubGrub returns `SAT` iff the brute-force oracle returns `SAT`, and every returned solution satisfies 100% of dependency constraints!

---

## 6. Dual-Engine C++23 Module Scanner & Extended Unified DAG

### 6.1 Extended Built-In Fast Scanner (`argo.scanner`)
- `ModuleDeps` adds:
  - `std::optional<std::string> exported_module;` (primary `foo.bar` OR interface partition `foo.bar:part`)
  - `std::optional<std::string> impl_module;` (`module foo.bar;` OR internal partition `module foo.bar:part;`)
  - `bool is_partition = false;` (`true` iff module name contains `:`)
  - `std::string primary_module;` (prefix before `:`, or full module name)
  - `bool has_conditional_import = false;`
- **Tokenization additions**:
  - Track line-start `#` preprocessor directives: if `#if`, `#ifdef`, `#ifndef`, `#elif` occurs before all `module`/`import` statements end (i.e., before the first non-directive declaration at `brace_depth == 0`), mark `has_conditional_import = true`.
  - Extend `parse_module_name` to accept `ident(.ident)*(:ident(.ident)*)? ;` AND partition-only shorthand `:ident(.ident)* ;` (on `[export] import :part;`, resolved immediately to `primary_module + ":part"`).

### 6.2 `clang-scan-deps` P1689R5 Adapter (`argo.scanner`)
- Invoked per file when `scanner == "clang-scan-deps"` or (`scanner == "auto"` && `fast_deps.has_conditional_import`).
- Runs via `ProcessRunner`:
  ```
  clang-scan-deps-21 -format=p1689 -- <clang++> -std=c++23 -stdlib=libc++ <defines/includes/flags> -x c++-module <file> -c -o /dev/null
  ```
- Parses stdout JSON via `argo.json`:
  - `rules[0].provides[0].logical-name` + `is-interface` → sets `exported_module` (if `is-interface == true`) or `impl_module` (if partition/impl).
  - `rules[0].requires[*].logical-name` → populates `imports`.
- **Cache v2 (`.scan_cache`)**:
  - Header `ARGO_SCAN_CACHE_V2 <mode> <defines_fp>`.
  - Each record stores `path | mtime_ns | size | exported | impl | is_part | primary | cond | imports...`.
  - Invalidated cleanly per entry on `(mtime_ns, size)` change or globally if `mode`/`defines_fp` changes.

### 6.3 Extended Unified Cross-Package DAG (`argo.build.engine`)
- **Partition & Implementation Unit Edges**:
  - **Interface Partition** (`export module A:P;`): produces BMI `<pkg>_A__P.pcm` (node `p<k>:pcm:A:P`) + `<obj>` (node `p<k>:obj:A:P`). Primary module `A` imports `:P` (normalized to `A:P`), so `p<k>:pcm:A` depends on `p<k>:pcm:A:P` automatically!
  - **Internal Partition** (`module A:P;`): produces BMI `<pkg>_A__P.pcm` (node `p<k>:pcm:A:P`) + `<obj>`. Never exported outside package `p<k>` (enforced in `plan_package_build`).
  - **Module Implementation Unit** (`module A;`, no `:`): produces `.o` ONLY (node `p<k>:src:<idx>`), with an implicit dependency edge on `p<k>:pcm:A` (and all transitive imports of `A` plus its own explicit imports). Because it emits no `.pcm`, it never blocks downstream modules!
  - **Filename Sanitization**: Module name `:` is encoded as `--` (distinct from `.` → `__`) so `a.b:c` → `a__b--c.pcm` has zero collisions with `a.b.c` → `a__b__c.pcm`.
  - **Workspace Shared DAG**: In a multi-package Workspace with selected targets `[pkg_a, pkg_b]`, `compile_workspace_parallel` fuses the union of their transitive dependency graphs into ONE DAG with shared `target/<profile>/deps/` and per-package `pcm`/`obj` subdirectories, ensuring shared workspace crates compile **once** even when building `--workspace`.

---

## 7. `GccToolchain` & P1184 Module Mapper Protocol (`argo.toolchain`)

### Differences from Clang 21
| Aspect | `ClangToolchain` (Clang 21 + libc++) | `GccToolchain` (GCC 15 + libstdc++) |
| :--- | :--- | :--- |
| `std` module source | `.../c++/v1/std.cppm` | `/usr/include/c++/15/bits/std.cc` |
| BMI extension | `.pcm` | `.gcm` |
| Module flags | `-std=c++23 -stdlib=libc++ -fmodule-file=M=P` | `-std=c++23 -fmodules -fmodule-mapper=<mapfile>` |
| Precompile + Obj | Split (`--precompile` + `-c`) or combined (`-fmodule-output=`) | Single invocation `-fmodules -c` emits both `.gcm` (at mapper path) and `.o` |

### Exact `GccToolchain` Module-Mapper Algorithm
1. **GCC `std.gcm` Global Cache**:
   - Fingerprint includes `g++ --version`, `std.cc` path, `opt_level`, `debug`, `target_triple`, and ABI/sanitizer flags.
   - Write mapper file `<std_dir>/std.map`:
     ```
     std <std_dir>/std.gcm.tmp.<pid>
     ```
   - Invoke `g++ -std=c++23 -fmodules -fmodule-mapper=<std_dir>/std.map -c <std.cc> -o <std_dir>/std.o.tmp.<pid>`.
   - Atomically commit `std.gcm` and `std.o` via `rename`!
2. **User Module Compilation with Early-Cutoff**:
   - For module `M` with transitive dependencies `deps`, write deterministic mapper file `<pcm_dir>/<sanitized>.map`:
     ```
     <dep.name> <dep.pcm_path>
     ...
     <M> <output_gcm>.tmp.<pid>
     ```
   - Invoke `g++ -std=c++23 -fmodules -fmodule-mapper=<map> -x c++ -c <cppm> -o <output_obj>`.
   - Call `argo::fs::commit_file_if_changed(<output_gcm>.tmp.<pid>, <output_gcm>)` so unchanged `.gcm` preserves mtime (Early-Cutoff works identically on GCC!).
   - Clean up `.map` (or keep deterministically in `pcm_dir` for `compdb`).
3. **Compiler Wrapper (`--wrapper` / `ARGO_WRAPPER`)**:
   - Prepends `opts.wrapper` (e.g., `"sccache"`) as `argv[0]` before the compiler path on `.cpp` / `.cppm` invocations (and includes `wrapper` in `fingerprint` only if non-deterministic flags change, preserving clean binary output).
   - Never prepends wrapper to `ar` or linker-only invocations.

---

## 8. Incremental `build.cpp` Execution & Caching Algorithm

### Execution Pipeline (Per Package, Topological Order)
1. **Host Build-Script Compilation**:
   - Build `[build-dependencies]` (if any) into `target/<profile>/build/deps/` using the **host** `Toolchain` (ignoring `--target`).
   - Compile `<pkg>/build.cpp` into `target/<profile>/build/<pkg>-<pkg_hash>/build_script` (incrementally skipped when `build.cpp` and build-dep BMIs/archives are older than `build_script`).
2. **Rerun Cache Check (`.build_script.cache`)**:
   - Load previous JSON/line cache containing `{ script_bin_mtime, script_bin_size, directives, rerun_paths: [(path, exists, mtime_ns, size)], rerun_envs: [(key, opt_val)] }`.
   - **Fast Path (Skip Execution)**: If cache exists, `build_script` `(mtime, size)` matches, every watched path's `(exists, mtime_ns, size)` matches, and every watched env var's current value matches → reuse cached `BuildScriptOutput` directly in `< 1ms`!
   - **Default Watch List**: If previous run emitted zero `rerun-if-*` directives, watch `Argo.toml` + `build.cpp` + recursive scan of `<pkg>/src` and `<pkg>/include`.
3. **Execution & Directive Ingestion**:
   - Create `OUT_DIR = target/<profile>/build/<pkg>-<pkg_hash>/out`.
   - Launch `build_script` via `PosixProcessRunner` with `working_dir = <pkg_root>`, `capture_stderr_separately = true`, and `env_overrides = { OUT_DIR, ARGO_MANIFEST_DIR, ARGO_PKG_NAME, ARGO_PKG_VERSION, ARGO_PROFILE, ARGO_OPT_LEVEL, ARGO_DEBUG, ARGO_TARGET, ARGO_TOOLCHAIN }`.
   - On non-zero exit: fail build immediately printing captured stderr.
   - Parse `stdout_output` line by line for `argo:` prefixes; collect directives into `BuildScriptOutput`.
   - Snapshot `(exists, mtime_ns, size)` of every `rerun-if-changed` path and current value of every `rerun-if-env-changed` variable; atomically persist `.build_script.cache`.
4. **Propagation**: Merge `include_dirs`, `defines`, `flags`, `link_search`, `link_libs` into that package's `CompileOptions` (and propagate `link_search`/`link_libs` upward to dependent binaries/tests).

---

## 9. Deterministic Tarball Packaging, Path-Traversal Guard & Cache Layout

### On-Disk Global Cache Layout (`$ARGO_CACHE_DIR` / `$XDG_CACHE_HOME/argo` / `$HOME/.cache/argo`)
```
<cache_root>/
├── std/<std_fp>/                  # Shared std.pcm/std.gcm + std.o
├── git/
│   ├── db/<name>-<url_hash>/      # Bare mirror clone (git clone --mirror)
│   └── checkouts/<name>-<hash>/<short_rev>/  # Clean detached worktree checkout
└── registry/
    ├── index/<reg_hash>/          # Local git clone of Registry index repo
    ├── cache/<reg_hash>/<name>-<ver>.tar.gz  # Verified immutable tarballs
    └── src/<reg_hash>/<name>-<ver>/          # Extracted read-only source trees
```

### Deterministic `.tar.gz` Creation (`argo publish`)
1. Collect package files respecting exclusions (`.git/`, `target/`, `.argo/`, `.DS_Store`, `*.tmp.*`), sorted lexicographically by relative POSIX path.
2. Stage or invoke GNU `tar` via `PosixProcessRunner` with deterministic flags:
   - `tar --sort=name --mtime=@0 --owner=0 --group=0 --numeric-owner --transform=s,^,<name>-<ver>/, -cf <tmp.tar> -T <sorted_file_list>`
   - `gzip -n -f <tmp.tar>` (`-n` omits filename & timestamp header from gzip stream!).
   - Compute `sha256_file(<tmp.tar.gz>)`.
   - **Invariant**: Publishing the exact same file tree twice on different timestamps produces **byte-identical** `.tar.gz` and identical SHA-256!

### Safe Tarball Extraction Algorithm
1. Verify `sha256_file(tarball) == expected_cksum` (abort immediately on mismatch).
2. Run `tar -tzf <tarball>` with `capture_output = true`.
3. Validate **every** listed entry path `e`:
   - Reject empty, leading `/`, NUL byte, or any path segment equal to `..`.
   - Verify expected root prefix `<name>-<ver>/` (or normalized relative path inside staging dir).
4. Run `tar -tvzf <tarball>` to reject symlinks/hardlinks whose target starts with `/` or contains `..`.
5. Extract into `<src_dir>.tmp.<pid>` via `tar -xzf <tarball> -C <tmp_dir> --no-same-owner --no-same-permissions`, then atomically rename `<tmp_dir>/<prefix>` → `<src_dir>`.

---

## 10. Thread-Safe `PosixProcessRunner` Dual-Pipe & Environment Override

### Why `setenv()` is Forbidden
`argo` runs compilation, tests, `clippy`, and `build.cpp` across worker threads in `argo.pool`. Calling POSIX `setenv()` mutates process-global `environ` and causes UB/data races.

### Algorithm (`PosixProcessRunner::run`)
1. **Isolated `envp` Construction**:
   - If `spec.env_overrides.empty()`, pass `environ` directly to `posix_spawn`.
   - Otherwise copy `environ` into a local `std::map<std::string, std::string>`, overlay `spec.env_overrides`, serialize into `std::vector<std::string> env_storage` (`"KEY=VALUE"`), and build a null-terminated `std::vector<char*> envp` passed directly to `posix_spawn` — 100% thread-safe!
2. **Deadlock-Free Dual-Pipe Capture (`capture_stderr_separately == true`)**:
   - Create two `pipe()` pairs (`out_pipe[2]`, `err_pipe[2]`) with `O_CLOEXEC`.
   - Wire `posix_spawn_file_actions_adddup2` (`out_pipe[1] -> STDOUT_FILENO`, `err_pipe[1] -> STDERR_FILENO`).
   - Close write ends in parent; set read ends `O_NONBLOCK`.
   - Multiplex both read fds with POSIX `poll(fds, 2, -1)` until both reach EOF, draining into `stdout_output` and `stderr_output` (and `output = stdout_output + stderr_output` for backward compatibility).
   - Reap child via `waitpid(pid, &status, 0)` retrying on `EINTR`.
- **Complexity**: $O(\text{bytes emitted})$ with zero deadlock risk regardless of pipe buffer size (64 KiB Linux default).

---

## 11. Stage 3 Exit Gate Checklist

- [x] Concrete data structures and exact algorithms specified for every non-trivial mechanism (SHA-256, JSON, TOML 1.0 + span editor, SemVer 2.0 interval algebra, PubGrub CDCL + derivation formatter, dual-engine module scanner + partition/impl DAG, GCC P1184 module mapper, `build.cpp` rerun cache, deterministic `.tar.gz` + traversal guard, thread-safe dual-pipe `posix_spawn`).
- [x] Complexity bounds, concurrency safety, and atomic on-disk layouts explicitly specified.
- [x] Independent reference oracles defined (NIST CAVP / `sha256sum` for SHA-256; brute-force backtracking solver for PubGrub).
- [x] Zero production code edited prior to Stage 3 approval.
