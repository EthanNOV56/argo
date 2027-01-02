# Argo Windows Adaptation Specification (Phase 2 + Phase 3)

> **Stage 2 — Specification Document (*What*)**  
> **Upstream Gate**: Frozen Stage 1 Architecture ([windows-adaptation-architecture.md](../architecture/windows-adaptation-architecture.md)).  
> **Scope**: External CLI & platform directory contracts, Windows toolchain selection & priority, `Argo.toml` quoted dotted target tables (`[target.'cfg(...)'.<section>]`), `cfg(...)` predicate grammar & active-target semantics, `[profile.*].crt`, cross-backend `[lints.cxx]` translation, `Toolchain` artifact/flag/depfile/compdb contracts for MSVC / Windows Clang / Clang-cl, archive & `file://` security contracts, caller-first C++23 module APIs, CMake 4.1+ / preset / CI contracts, and 57-test verification gates.  
> **Out of Scope**: Concrete Win32 handle/pipe/Job-Object/watcher state machines, `LockFileEx` reentrancy tables, `ustar` + RFC 1952 `.gz` byte layouts, `cfg(...)` recursive-descent AST internals, VS snapshot caching mechanics, `@rsp` spilling rules, and complexity proofs (deferred to **Stage 3 — Algorithm**).

---

## 1. Platform Directory, Environment & CLI Contracts

### 1.1 Windows Directory Conventions & Precedence
On Windows (`_WIN32`), Argo separates user configuration / installed executables from rebuildable caches:

| Domain | Precedence (Highest First) | Concrete Windows Layout |
| :--- | :--- | :--- |
| **Config & `argo install` Root** | 1. `--root <dir>` (`install`/`uninstall` only)<br>2. `%ARGO_INSTALL_ROOT%` (`install`/`uninstall` only)<br>3. `%ARGO_HOME%`<br>4. `%USERPROFILE%\.argo` | `%USERPROFILE%\.argo\config.toml`<br>`%USERPROFILE%\.argo\aliases.toml`<br>`%USERPROFILE%\.argo\.argo-crates.toml`<br>`%USERPROFILE%\.argo\bin\<name>.exe` |
| **Global Cache Root** (`std` BMIs, Git, Registry, CAS, VS env snapshots) | 1. Explicit API override<br>2. `%ARGO_CACHE_DIR%` (`off` / `none` / `0` disables global caching)<br>3. `%LOCALAPPDATA%\argo\cache`<br>4. Fallback `%USERPROFILE%\.argo\cache`<br>5. System temp directory (`std::filesystem::temp_directory_path() / "argo-cache"`) | `%LOCALAPPDATA%\argo\cache\std\<fp>\`<br>`%LOCALAPPDATA%\argo\cache\git\{db,checkouts}\`<br>`%LOCALAPPDATA%\argo\cache\registry\{index,sparse,cache,src}\`<br>`%LOCALAPPDATA%\argo\cache\cas\{blobs,meta}\`<br>`%LOCALAPPDATA%\argo\cache\msvc-env\<key>.json` |

- **Unix Preservation Invariant**: On Linux and macOS, existing precedence (`$ARGO_HOME` / `$HOME/.argo`, `$ARGO_INSTALL_ROOT` / `$HOME/.local`, `$ARGO_CACHE_DIR` / `$XDG_CACHE_HOME/argo` / `$HOME/.cache/argo`) remains completely unchanged.
- **Global Config Fallback**: On Windows, when `HOME` is unset, `global_config` falls back to `USERPROFILE` (with `EnvSnapshot` supporting an optional `userprofile` field for deterministic unit tests).

### 1.2 Toolchain Selection & Windows Default Priority
- **Valid `--toolchain` / `ARGO_TOOLCHAIN` / `config.toml [build].toolchain` Values**:
  - `is_valid_toolchain()` accepts `"clang"`, `"gcc"`, `"msvc"`, and `"clang-cl"` (rejecting any other value with a diagnostic listing all four valid backends).
- **Automatic Discovery Priority (when no explicit toolchain is configured)**:
  - **Windows**: `msvc` -> `clang` -> `clang-cl`
  - **Linux / macOS**: `clang` -> `gcc` (unchanged)
- **Explicit Override Precedence**: CLI `--toolchain` -> `ARGO_TOOLCHAIN` -> `<workspace>/.argo/config.toml` -> `%ARGO_HOME%\config.toml` -> host auto-detection.

### 1.3 New & Adapted CLI Subcommand Contracts

| Subcommand / Feature | Windows Observable Contract & Exit Codes |
| :--- | :--- |
| **`argo completions powershell`** | Added alongside `bash`, `zsh`, and `fish` (`ShellKind::PowerShell`; case-insensitive `"powershell"` or `"pwsh"`). Emits a self-contained PowerShell `Register-ArgumentCompleter -Native -CommandName argo` script covering all 35 subcommands, global flags, subcommand flags, and enum choices to **stdout** and exits `0`. |
| **`argo irim`** | On Windows, runs the supported ASan subset (`/fsanitize=address` on MSVC / `-fsanitize=address` on Clang, omitting LSan/UBSan flags unsupported by MSVC/Windows runtime) under isolated `irim-asan` artifacts, and prints a clear Cargo-style `Warning` explaining that LSan and TSan passes are skipped on Windows rather than failing with invalid compiler flags. |
| **`argo fuzz`** | When invoked with `--toolchain msvc` (or auto-selected `msvc`), fails fast (exit `1`) with an actionable diagnostic explaining that libFuzzer is unsupported on native MSVC and directing the user to `--toolchain clang` or `--toolchain clang-cl`. |
| **`argo bloat`** | Section parser recognizes PE/COFF `.rdata` (folded into `SectionSizes::rodata` alongside ELF `.rodata` and Mach-O `__const`). When `llvm-size`/`size` or `llvm-nm`/`nm` are unavailable or PE/PDB symbol tables yield no symbol sizes, degrades gracefully with an actionable diagnostic rather than crashing or printing corrupt output. |
| **`argo doc --open`** | Opens generated `<output_dir>\index.html` using Windows native file association launcher via `NativeProcessRunner` (instead of POSIX `xdg-open`), failing cleanly with the HTML path if launch fails. |
| **`argo doctor`** | Probes Windows-native toolchains (`cl.exe`, `link.exe`, `lib.exe`, MSVC `std.ixx`, `vswhere.exe`, active/cached VS Dev Env, Windows SDK `INCLUDE`/`LIB`, `clang++.exe`, `clang-cl.exe`, `lld-link.exe`, `llvm-lib.exe`), companion tools (`clangd.exe`, `clang-format.exe`, `clang-tidy.exe`, `clang-scan-deps.exe`, `git.exe`, `tar.exe`, `curl.exe`, `cmake.exe`, `ninja.exe`, `pkg-config.exe`, `xrepo`), `%LOCALAPPDATA%\argo\cache` breakdown, and `%USERPROFILE%\.argo\bin` presence on `PATH`. |
| **`argo ide`** | Discovers `clangd.exe` across `PATH`, VS-bundled LLVM (`VC\Tools\Llvm\x64\bin`), and standard LLVM install roots; detects Windows editors (VS Code, Cursor, Zed, CLion, Neovim, Helix) using env vars, project markers, and `%APPDATA%`/`%LOCALAPPDATA%`; writes Windows-clean `.clangd` and editor config files. |
| **External Plugins (`argo-<name>`)** | On Windows, splits `PATH` on `;` (not `:`), probes `<dir>\argo-<name>.exe` and `%PATHEXT%` entries (`.EXE`, `.CMD`, `.BAT`, `.COM`) case-insensitively, and launches via `NativeProcessRunner` forwarding argv and exit code. |
| **`argo bench --pin <cpus>`** | Reuses `parse_cpu_list`, spawning the benchmark executable suspended (`CREATE_SUSPENDED`), applying `SetProcessAffinityMask` before resuming execution. |
| **`argo install` / Self-Upgrade** | Installs `<bin>.exe` into `<root>\bin\` and records `<bin>` in `<root>\.argo-crates.toml`. Replacing a currently running `.exe` (such as `argo install --path . --force` upgrading itself) succeeds transparently via the `.old` rename dance. |
| **Console Startup (`main.cpp` / `argo.ui`)** | Calls `argo::ui::init_console()` once at startup to set UTF-8 console code pages (`CP_UTF8`) and enable `ENABLE_VIRTUAL_TERMINAL_PROCESSING` when `_isatty(_fileno(stderr))` is true and `--color` permits ANSI output. |

---

## 2. `Argo.toml` Cross-Platform Target, CRT & Lint Schemas

### 2.1 Quoted Dotted Table Headers (`argo.toml`)
- Both `argo::toml::parse()` and `argo::toml::Editor` MUST support single-quoted (`'...'`) and double-quoted (`"..."`) segments inside dotted table headers:
  ```toml
  [target.'cfg(windows)'.build]
  links = ["ws2_32", "bcrypt"]

  [target.'cfg(all(unix, clang))'.profile.dev]
  flags = ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]

  [target."cfg(msvc)".dependencies]
  win-helper = { path = "crates/win-helper" }
  ```
- **Parser Invariant**: Preserves exact segment hierarchy in `Document::root` (`root["target"]["cfg(windows)"]["build"]`) without splitting on `.` inside quoted segments, while preserving backward compatibility for flat table lookups (`get_table("profile.dev")`, `get_table("dependencies")`).
- **Comment-Preserving `Editor` Invariant**: `set_entry`, `remove_entry`, and internal section reindexing MUST recognize quoted dotted table headers as distinct sections, never merging them with `[build]` / `[dependencies]` / `[profile.dev]` and never corrupting quotes or comments in target headers during `argo add` / `argo remove`.

### 2.2 Cargo-Style `cfg(...)` Grammar & Active-Target Semantics (`argo.manifest`)

#### Formal Grammar (EBNF)
```ebnf
cfg_wrapper ::= "cfg" ws* "(" ws* expr ws* ")"
expr        ::= predicate
              | "all" ws* "(" ws* expr_list? ws* ")"
              | "any" ws* "(" ws* expr_list? ws* ")"
              | "not" ws* "(" ws* expr ws* ")"
expr_list   ::= expr (ws* "," ws* expr)* (ws* ",")?
predicate   ::= bare_ident
              | kv_key ws* "=" ws* quoted_string
```

#### Supported Predicates & Aliases

| Category | Bare Predicates | Equivalent Key-Value Predicate | Match Semantics |
| :--- | :--- | :--- | :--- |
| **OS** | `windows`, `linux`, `macos` | `target_os = "windows" \| "linux" \| "macos"` | Matches `ctx.os` |
| **OS Family** | `unix` | `target_family = "windows" \| "unix"` | `unix` matches `ctx.os == "linux" \|\| ctx.os == "macos"`; `windows` matches `ctx.os == "windows"` |
| **Architecture** | `x86_64`, `aarch64` | `target_arch = "x86_64" \| "aarch64"` | Matches `ctx.arch` |
| **Compiler Backend** | `msvc`, `clang`, `clang-cl`, `gcc` | `compiler = "msvc" \| "clang" \| "clang-cl" \| "gcc"` | Matches `ctx.compiler` |

- **Combinator Semantics**:
  - `all(e1, e2, ...)`: logical AND (`all()` with 0 args evaluates to `true`).
  - `any(e1, e2, ...)`: logical OR (`any()` with 0 args evaluates to `false`).
  - `not(e)`: logical negation (requires exactly 1 argument).
- **Strict Validation**: Unknown bare predicates, unknown key names, invalid key-value strings, unbalanced parentheses, trailing tokens, or `not()` with `!= 1` argument MUST fail manifest parsing with an explicit diagnostic referencing the offending `cfg(...)` expression.

#### Supported Target-Gated Subsections
Under `[target.'cfg(...)'.<section>]`, the following sections are valid:
- `build`: `flags`, `include_dirs`, `system_include_dirs`, `defines`, `private_defines`, `public_defines`, `links`, `link_dirs`, `link_flags`, `sources`, `exclude`, `pkg_config`, `pkg_config_paths`, `xrepo`.
- `profile.dev` and `profile.release`: `opt_level`, `debug`, `flags`, `link_flags`, `lto`, `crt`.
- `dependencies`, `dev-dependencies`, `build-dependencies`: full dependency entry syntax (Path, Git, Registry, Workspace, features, optional, bare config).
- `lints` (including `[target.'cfg(...)'.lints.cxx]`): `cxx`, `clippy_preset`, `clippy_checks`.

#### Active-Target Evaluation Semantics
1. **Deferred Parsing**: `parse_manifest()` validates every `cfg(...)` syntax and stores raw `TargetOverride` entries in `Manifest::target_overrides` without evaluating them (since `compiler` may not be finalized until `--toolchain` / auto-detection runs).
2. **Active Context Resolution**: Before PubGrub dependency resolution, `Argo.lock` reconciliation, and build planning, Argo constructs `TargetContext{os, arch, compiler}` and calls `apply_target_overrides(manifest, ctx)`:
   - Evaluates each `TargetOverride` in manifest declaration order.
   - For matching overrides: appends array fields (`flags`, `exclude`, `links`, etc.), overlays explicitly set scalar fields (`opt_level`, `debug`, `lto`, `crt`, `clippy_preset`), and merges keyed maps/dependencies (target override wins on duplicate key).
   - Non-matching `[target.'cfg(...)'.*dependencies]` are **excluded** from PubGrub resolution and `Argo.lock` (active-target semantics).

### 2.3 `[profile.*].crt` CRT Linkage Contract
```toml
[profile.dev]
crt = "dynamic"    # default on Windows: /MDd

[profile.release]
crt = "static"     # Windows: /MT (default when omitted: "dynamic" -> /MD)
```
- **Allowed Values**: `""` (inherit/default), `"dynamic"`, `"static"`. Any other value fails manifest parsing.
- **Effective Windows Mapping**:

| Profile | `crt = "dynamic"` (Default) | `crt = "static"` |
| :--- | :--- | :--- |
| **Debug (`dev`)** | `/MDd` (MSVC & `clang-cl`) / `-fms-runtime-lib=dll_dbg` (`clang++`) | `/MTd` (MSVC & `clang-cl`) / `-fms-runtime-lib=static_dbg` (`clang++`) |
| **Release (`release`)** | `/MD` (MSVC & `clang-cl`) / `-fms-runtime-lib=dll` (`clang++`) | `/MT` (MSVC & `clang-cl`) / `-fms-runtime-lib=static` (`clang++`) |

- **Workspace Inheritance & Consistency**:
  - `[workspace.profile.*].crt` propagates to workspace members unless overridden.
  - All crates participating in a Windows workspace build MUST resolve to the same effective `crt` mode; conflicting member `crt` settings fail fast before compilation.
  - Effective `crt` is folded into `CompileOptions::crt`, `Toolchain::fingerprint()`, and `Toolchain::std_fingerprint()` so `std.ixx` BMIs and `std.obj` never cross-contaminate across `/MD`, `/MDd`, `/MT`, and `/MTd`.

### 2.4 Cross-Backend `[lints.cxx]` Translation Contract
`argo::manifest::lints_to_cxx_flags(const LintsConfig& lints, LintBackend backend)` translates portable `[lints.cxx]` entries for `LintBackend::GnuClang` (existing 1-arg default) and `LintBackend::Msvc` (used by `MsvcToolchain` and `ClangClToolchain`):

| `[lints.cxx]` Key | `LintBackend::GnuClang` (`warn` / `deny` / `allow`) | `LintBackend::Msvc` (`warn` / `deny` / `allow`) |
| :--- | :--- | :--- |
| `"all"` | `-Wall` / `-Wall -Werror` / `-w` | `/W4` / `/W4 /WX` / `/W0` |
| `"extra"` | `-Wextra` / `-Wextra -Werror` / *(omit)* | `/W4` / `/W4 /WX` / *(omit)* |
| `"pedantic"` | `-Wpedantic` / `-Wpedantic -Werror=pedantic` / `-Wno-pedantic` | `/permissive-` / `/permissive-` / *(omit)* |
| `"shadow"` | `-Wshadow` / `-Werror=shadow` / `-Wno-shadow` | `/w14456 /w14457 /w14458 /w14459` / `/we4456 /we4457 /we4458 /we4459` / `/wd4456 /wd4457 /wd4458 /wd4459` |
| `"conversion"` | `-Wconversion` / `-Werror=conversion` / `-Wno-conversion` | `/w14242 /w14244` / `/we4242 /we4244` / `/wd4242 /wd4244` |
| `"return-type"` | `-Wreturn-type` / `-Werror=return-type` / `-Wno-return-type` | `/w14715` / `/we4715` / `/wd4715` |
| `"unused"` | `-Wunused` / `-Werror=unused` / `-Wno-unused` | `/w14100 /w14189` / `/we4100 /we4189` / `/wd4100 /wd4189` |
| Numeric MSVC ID (e.g. `"4996"`) | *(safely ignored)* | `/w1<N>` / `/we<N>` / `/wd<N>` |
| Unknown GNU-only name | `-W<name>` / `-Werror=<name>` / `-Wno-<name>` | *(safely ignored — never emits invalid `/W` flag)* |

### 2.5 Cross-Platform `scaffold.cppm` Template Contract
`argo new` and `argo init` emit a portable `Argo.toml` that gates Clang Unix sanitizer flags cleanly under `[target.'cfg(all(unix, clang))'.profile.dev]`:
```toml
[profile.dev]
opt_level = 0
debug = true

[target.'cfg(all(unix, clang))'.profile.dev]
flags = ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
```
This ensures every newly created project builds out of the box on Windows (MSVC, Clang, Clang-cl), Linux, and macOS without manual manifest edits.

---

## 3. Windows Toolchain, Artifact, `compdb` & Ecosystem Contracts

### 3.1 Extended `Toolchain` Virtual API & Artifact Naming Matrix
Hardcoded Unix assumptions (`.o`, `lib*.a`, `lib*.so`, extensionless executables, `-Wl,-rpath`, `:` path lists) are eliminated across `argo-build`, `argo-tools`, and `argo-cli` by routing all platform naming and ABI queries through `argo::toolchain::Toolchain`:

| Virtual Method / Property | Linux / macOS (`ClangToolchain` / `GccToolchain`) | Windows `MsvcToolchain` (`cl.exe`) | Windows `ClangToolchain` (`clang++.exe`) | Windows `ClangClToolchain` (`clang-cl.exe`) |
| :--- | :--- | :--- | :--- | :--- |
| `toolchain_id()` | `"clang"` / `"gcc"` | `"msvc"` | `"clang"` | `"clang-cl"` |
| `module_extension()` | `.pcm` / `.gcm` | `.ifc` | `.pcm` | `.pcm` |
| `object_extension()` | `.o` | `.obj` | `.obj` | `.obj` |
| `exe_extension()` | `""` | `.exe` | `.exe` | `.exe` |
| `static_lib_filename(n)` | `lib<n>.a` | `<n>.lib` | `<n>.lib` | `<n>.lib` |
| `shared_lib_filename(n)` | `lib<n>.so` / `lib<n>.dylib` | `<n>.dll` | `<n>.dll` | `<n>.dll` |
| `import_lib_filename(n)` | `""` | `<n>.lib` | `<n>.lib` | `<n>.lib` |
| `depfile_format()` | `Makefile` (`-MMD -MF`) | `MsvcJson` (`/sourceDependencies`) | `Makefile` (`-MMD -MF`) | `Makefile` (`-MMD -MF` / `/clang:-MMD`) |
| `runtime_lib_env_var()` | `LD_LIBRARY_PATH` / `DYLD_LIBRARY_PATH` (`:`) | `PATH` (`;`) | `PATH` (`;`) | `PATH` (`;`) |
| `lints_to_flags(lints)` | `LintBackend::GnuClang` | `LintBackend::Msvc` | `LintBackend::GnuClang` | `LintBackend::Msvc` |
| `stdlib_name()` | `"libc++"` / `"libstdc++"` | `"msvc-stl"` | `"msvc-stl"` | `"msvc-stl"` |
| `supports_response_files()` | Optional | Mandatory UTF-8 `@rsp` spill | Mandatory UTF-8 `@rsp` spill | Mandatory UTF-8 `@rsp` spill |

### 3.2 Concrete Windows Compiler Backend Contracts

#### A. Shared VS / MSVC / Windows SDK Discovery (`argo.toolchain.msvc_env`)
- **Active Developer Shell Reuse**: If `VSCMD_VER` or (`VCINSTALLDIR` + `INCLUDE` + `LIB`) is already set in the environment, reuse the active toolset and SDK paths directly with zero batch-script invocations.
- **Zero-Setup Auto-Discovery**: Otherwise locate `vswhere.exe` (`%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe`), discover the latest VS / Build Tools instance containing `Microsoft.VisualStudio.Component.VC.Tools.x86.x64`, locate `VC\Tools\MSVC\<ver>\modules\std.ixx`, and execute `vcvarsall.bat` (fallback `VsDevCmd.bat`) **once**, caching the resulting `{PATH, INCLUDE, LIB, LIBPATH, WindowsSdkDir, VCToolsInstallDir}` snapshot atomically under `%LOCALAPPDATA%\argo\cache\msvc-env\`.

#### B. Native `MsvcToolchain` (`cl.exe` / `link.exe` / `lib.exe`)
- **Edition -> Standard Mapping**:
  - `14` -> `/std:c++14`, `17` -> `/std:c++17`, `20` -> `/std:c++20`, `26` -> `/std:c++latest`.
  - `23`: auto-probes `/std:c++23preview` against the discovered `cl.exe` (cached in-process); falls back cleanly to `/std:c++latest` on older MSVC toolsets where `/std:c++23preview` is unsupported.
  - `11`: emits `/std:c++14` (MSVC's minimum standard mode) with a verbose note.
- **Baseline Safety & Diagnostic Flags**: `/nologo /utf-8 /EHsc /permissive-`, system include isolation via `/external:I <dir> /external:W0`, optimization `/Od` (level 0) / `/O1` (level 1) / `/O2` (levels 2–3), debug symbols `/Z7` (embeds debug info in `.obj` so parallel `argo.pool` workers avoid `vc140.pdb` write-lock contention while `link.exe /DEBUG` emits a full `.pdb`; user flags may still override with `/Zi /FS`), CRT linkage `/MDd` / `/MD` / `/MTd` / `/MT`.
- **C++23 Module Pipeline**:
  - Compiles `std.ixx` and user module interfaces/partitions via `/c /interface /TP <file> /ifcOutput <mod>.ifc.tmp /Fo<obj>` with transitive `/reference <mod>=<path>.ifc`, committing `<mod>.ifc` via `commit_file_if_changed` (preserving Early-Cutoff restat!).
  - Internal module partitions (`module M:P;`) use `/internalPartition /ifcOutput <mod>.ifc.tmp`.
  - Module implementation units (`module M;`) compile via `/c /TP <file> /Fo<obj>` with `/reference` mappings (no `.ifc` output).
  - Preprocessor-aware module scanning uses `cl.exe /nologo /scanDependencies <out.json> /TP /c /FoNUL ...` feeding directly into Argo's existing P1689R5 parser (`parse_p1689_json`).
  - Header dependency tracking emits `/sourceDependencies <obj>.dep.json`, parsed by `argo::cas::parse_msvc_depfile_json`.
- **Archiving & Linking**:
  - Static archive (`lib` and `staticlib`): `lib.exe /nologo /OUT:<name>.lib <objs...>` (note: Windows `lib.exe` produces standalone COFF archives directly).
  - Executable: `link.exe /nologo /OUT:<name>.exe [/DEBUG] [/LIBPATH:<dir>] <objs...> <libs...>`.
  - Shared library (`cdylib`): `link.exe /nologo /DLL /OUT:<name>.dll /IMPLIB:<name>.lib <objs...> <libs...>`, relying on standard Windows `__declspec(dllexport)` or `.def` exports.

#### C. Windows `ClangToolchain` (`clang++.exe` GNU Driver, MSVC ABI)
- Targets the Windows MSVC ABI using MSVC STL's `std.ixx` (located via shared `msvc_env`), `lld-link.exe` (fallback `link.exe`), and `llvm-lib.exe` (fallback `lib.exe` / `llvm-ar.exe`).
- Drops Unix-only flags on Windows MSVC ABI: omits `-stdlib=libc++`, omits `-fPIC` (unnecessary/ignored on Win64 PE/COFF), omits `-Wl,-soname,...`, and substitutes `NUL` for `/dev/null` in `-###` native-arch probes and `clang-scan-deps` invocations.
- Preserves Clang's C++23 module flags (`-x c++-module`, `--precompile` / `-fmodule-output=`, `-fmodule-file=M=P`), `-MMD -MF` Makefile depfiles (handled safely by `cas.cppm`'s Windows drive-letter fix), and CRT flags aligned with `[profile.*].crt`.

#### D. `ClangClToolchain` (`clang-cl.exe` Thin MSVC-Flag Driver)
- Combines MSVC-style compile flags (`/nologo`, `/utf-8`, `/EHsc`, `/permissive-`, `/MDd`/`/MD`/`/MT`, `/W4`, `/external:I`, `/external:W0`, `/Od`/`/O2`, `/Z7`, `/std:c++23preview` or `/std:c++latest`) with Clang's C++23 module pipeline (`/clang:-x`, `/clang:c++-module`, `/clang:-fmodule-output=<mod>.pcm.tmp`, `/clang:-fmodule-file=<mod>=<path>.pcm`, Early-Cutoff `.pcm` commit, `clang-scan-deps` P1689R5), archiving via `llvm-lib` and linking via `lld-link`.

### 3.3 `compdb` (`compile_commands.json`) `clangd` Compatibility Contract
- Every Windows backend generates valid `compile_commands.json` with normalized paths.
- When generating entries from `MsvcToolchain`, `compdb` preserves the MSVC compiler command, standard flag, include/system-include paths, defines, and user flags while **stripping/omitting `clangd`-incompatible MSVC BMI flags** (`/interface`, `/internalPartition`, `/ifcOnly`, `/ifcOutput`, `/ifcOutput:...`, `/reference`, `/reference:...`, `/ifcSearchDir`, `/sourceDependencies`), allowing `clangd` to parse MSVC C++23 projects cleanly without choking on `.ifc` binary format incompatibilities.

### 3.4 Windows Build-System & Ecosystem Bridge Contracts
- **Runtime DLL Search-Path Injection**: On Windows, `test_runner`, `run`, `bench`, `examples`, and `build_script` prepend `<profile_dir>` and `<profile_dir>\deps` (plus any `link_dirs` containing `.dll`s) to `PATH` separated by `;` (never emitting `-Wl,-rpath` or mutating `LD_LIBRARY_PATH`).
- **`argo.cc` (`cc_helper.cppm`)**:
  - Auto-detects Windows compiler/archiver from `ARGO_TOOLCHAIN` / `CC` / `CXX` (supporting `cl.exe` + `lib.exe` as well as `clang.exe`/`clang++.exe` + `llvm-lib.exe`/`ar`).
  - When targeting MSVC, translates `Build` fluent options to `/nologo /c /Fo<obj> /I<dir> /D<def> /Od|/O2 /Z7 /MDd|/MD|/MT` and archives `<name>.lib` via `lib.exe /nologo /OUT:<out_dir>\<name>.lib`.
  - In `CMakeBuild`, passes `--config <Debug|Release>` to both `cmake --build` and `cmake --install` on Windows so multi-config Visual Studio generators select the matching profile configuration.
- **`pkg_config.cppm` & `xrepo.cppm`**:
  - Uses `;` to join/prepend `PKG_CONFIG_PATH` on Windows.
  - Preserves Windows path backslashes (e.g., `C:\libs\include`) during output tokenization without corrupting drive-letter paths.
  - Recognizes Windows `.lib` direct library paths and MSVC-style flags (`/I`, `/D`, `/LIBPATH:`, `foo.lib`) alongside GNU `-I`, `-D`, `-L`, `-l`.
  - `xrepo` computes MSVC/Clang-Windows ABI configs (`vs_runtime=MD`/`MDd`/`MT`/`MTd`, no `-stdlib=libc++` on MSVC ABI).

---

## 4. Archive Portability & Path Security Contract (`argo-resolver`)

1. **Deterministic Pure C++23 `.tar.gz` Writer (`pack_deterministic_tarball`)**:
   - Emits valid POSIX `ustar` 512-byte headers (`mtime = 0`, `uid = 0`, `gid = 0`, `uname = ""`, `gname = ""`, `mode = 0644`, lexicographically sorted `/` relative paths, `prefix`/`name` split up to 255 bytes, two 512-byte zero EOF blocks) wrapped in a valid RFC 1952 `.gz` stream (`MTIME = 0`, `OS = 255`, RFC 1951 stored blocks, IEEE CRC-32 + `ISIZE`).
   - Requires **zero** external `tar` or `gzip` processes during `argo publish` / packaging and produces byte-for-byte identical `.tar.gz` archives and SHA-256 digests across Windows, Linux, and macOS.
2. **Hardened `bsdtar` / GNU `tar` Extraction (`extract_verified_tarball`)**:
   - Verifies SHA-256 checksum before listing or extracting.
   - `contains_unsafe_path_segment()` MUST reject: empty paths, NUL bytes, leading `/` or `\`, any `..` segment, and **Windows drive-letter prefixes** (`[A-Za-z]:...`, e.g., `C:evil.txt`, `C:\evil.txt`, `d:/evil.txt`).
   - Omits GNU-only `--force-local` flag so both Windows `System32\tar.exe` (`bsdtar`) and Linux GNU `tar` execute cleanly; detects symlinks/hardlinks across both GNU `tar` and `bsdtar` `-tvzf` listings.
3. **`file://` URL Normalization (`registry.cppm` & `sparse_registry.cppm`)**:
   - `file:///C:/dir/repo` -> `C:/dir/repo`
   - `file://C:/dir/repo` -> `C:/dir/repo`
   - `file:///tmp/repo` -> `/tmp/repo` (Unix paths preserved unchanged)
   - `sparse_registry` invokes Windows `System32\curl.exe` cleanly via explicit argv without shell quoting regressions.

---

## 5. Caller-First Public C++23 Module API Contracts

All fallible public APIs return `std::expected<T, std::string>`, never throw across module boundaries, and accept injected `ProcessRunner&` / `EnvSnapshot` / `Toolchain&` dependencies for deterministic unit testing:

| Module (Owning Crate) | Key New / Extended Public Types & Functions |
| :--- | :--- |
| **`argo.process.native`** (`argo-core`) | `NativeProcessRunner final : public ProcessRunner` (backed by `posix_process.cppm` on Unix, `win32_process.cppm` on Windows). |
| **`argo.process`** (`argo-core`) | `win32_quote_arg(string_view) -> string`, portable `StdSystemRunner` exit-code decoding on `_WIN32`. |
| **`argo.watch`** (`argo-core`) | `NativeFileWatcher final : public FileWatcher` (backed by `posix_watch.cppm` on Unix, `win32_watch.cppm` on Windows). |
| **`argo.fs`** (`argo-core`) | Cross-platform `TargetDirLock` (`flock` / `LockFileEx`), Windows `.old` dance in `install_executable`, bounded transient rename retries in `write_text_file_atomic` & `commit_file_if_changed`. |
| **`argo.ui`** (`argo-core`) | `init_console() noexcept` (Windows UTF-8 code page + VT activation), cross-platform `is_stderr_tty()`. |
| **`argo.cas`** (`argo-core`) | Drive-letter-safe `parse_makefile_depfile`, `"ifc"` in `is_bmi_role`, `parse_msvc_depfile_json(string_view) -> expected<vector<path>, string>`. |
| **`argo.toml`** (`argo-toml`) | Quoted dotted table header support in `parse()` and `Editor::{set_entry, remove_entry}`. |
| **`argo.manifest`** (`argo-toml`) | `TargetContext{os, arch, compiler}`, `host_target_context(compiler)`, `evaluate_cfg(expr, ctx) -> expected<bool, string>`, `TargetOverride`, `Manifest::target_overrides`, `apply_target_overrides(manifest, ctx)`, `ProfileConfig::crt`, `LintBackend{GnuClang, Msvc}`, `lints_to_cxx_flags(lints, backend)`. |
| **`argo.global_config`** (`argo-toml`) | `is_valid_toolchain` accepting `"msvc"` and `"clang-cl"`; `EnvSnapshot::userprofile`; Windows `%ARGO_HOME%` -> `%USERPROFILE%\.argo`. |
| **`argo.git_source`** (`argo-resolver`) | Windows `resolve_cache_root` (`%ARGO_CACHE_DIR%` -> `%LOCALAPPDATA%\argo\cache` -> `%USERPROFILE%\.argo\cache`); bounded rename retry on Windows. |
| **`argo.registry` / `argo.sparse_registry`** (`argo-resolver`) | Pure C++23 `pack_deterministic_tarball` (ustar + RFC 1952 `.gz`), hardened `contains_unsafe_path_segment` (drive letters), `file_url_to_path` (`file:///C:/...`), `bsdtar`-safe `extract_verified_tarball`. |
| **`argo.toolchain`** (`argo-compiler`) | `DepfileFormat{Makefile, MsvcJson}`, `CompileOptions::crt`, extended `Toolchain` virtual methods (`toolchain_id`, `object_extension`, `exe_extension`, `static_lib_filename`, `shared_lib_filename`, `import_lib_filename`, `depfile_format`, `runtime_lib_env_var`, `lints_to_flags`), UTF-8 `@rsp` helper, Windows-adapted `ClangToolchain`. |
| **`argo.toolchain.msvc_env`** (`argo-compiler`) | `MsvcEnvInfo{install_path, toolset_version, std_ixx, cl_exe, link_exe, lib_exe, env_vars}`, `discover_msvc_env(runner, cache_root) -> expected<MsvcEnvInfo, string>`. |
| **`argo.toolchain.msvc`** (`argo-compiler`) | `MsvcConfig`, `discover_msvc_config(runner)`, `MsvcToolchain final : public Toolchain`. |
| **`argo.toolchain.clang_cl`** (`argo-compiler`) | `ClangClConfig`, `discover_clang_cl_config(runner)`, `ClangClToolchain final : public Toolchain`. |
| **`argo.scan_deps`** (`argo-compiler`) | `scan_file_msvc_p1689(...)` (`cl.exe /scanDependencies`) unified with `parse_p1689_json`. |
| **`argo.compdb`** (`argo-compiler`) | `sanitize_msvc_args_for_clangd(span<const string>) -> vector<string>`. |
| **`argo.cli.completions`** (`argo-cli`) | `ShellKind::PowerShell`, `generate_completions(ShellKind::PowerShell)`. |

---

## 6. CMake 4.1+ Bootstrap, 57-Test Migration & Windows CI Specification

### 6.1 CMake 4.1+ Compatibility & Presets
- **Minimum CMake Version**: `cmake_minimum_required(VERSION 4.1)` so Visual Studio 18's bundled CMake (`4.1.1-msvc1`) and standalone CMake `4.2+` both configure cleanly.
- **Auto `CMAKE_EXPERIMENTAL_CXX_IMPORT_STD` UUID & Windows Clang `std.ixx` Fallback**: Selects the exact experimental UUID matching `CMAKE_VERSION` (respecting an explicit user/cache override when already defined) before `project()`, enabling `CMAKE_CXX_MODULE_STD 1` on MSVC (`modules.json` via `VCToolsInstallDir`) and Unix Clang (`libc++.modules.json`). Because CMake 4.1's built-in `Clang-CXX-CXXImportStd.cmake` only supports `libc++` and `libstdc++` (rejecting MSVC STL `modules.json`), when `WIN32 AND CMAKE_CXX_COMPILER_ID STREQUAL "Clang"` and `"23"` is absent from `CMAKE_CXX_COMPILER_IMPORT_STD`, CMake disables `CMAKE_CXX_MODULE_STD` after `project()` and provides a fallback `STATIC` module library compiling MSVC's `std.ixx` (linked via `argo_options`).
- **Compiler-Aware `argo_options`**:
  - Non-MSVC GNU/Clang on Linux/macOS: preserves `-Wall -Wextra -Wpedantic -Wconversion -Wshadow -Werror=return-type -Wdeprecated-copy-dtor` and default Debug ASan+UBSan.
  - MSVC-CLI frontends (`CMAKE_CXX_COMPILER_ID STREQUAL "MSVC"` or `CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC"`): `/W4 /permissive- /utf-8 /EHsc /bigobj /D_CRT_SECURE_NO_WARNINGS /DNOMINMAX /DWIN32_LEAN_AND_MEAN` (with `/utf-8` and `_CRT_SECURE_NO_WARNINGS` aligned with CMake's `__cmake_cxx23` `std.ixx` module target to avoid C5050 BMI option mismatch warnings). Debug ASan is **OFF by default** on Windows; setting `ARGO_SANITIZER=asan` enables `/fsanitize=address` and strips incompatible `/RTC1`.
  - Clang GNU driver on Windows (`CMAKE_CXX_COMPILER_ID STREQUAL "Clang"` with `CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "GNU"`, where CMake still sets `MSVC=TRUE` via `CMAKE_CXX_SIMULATE_ID="MSVC"`): receives GNU-style warning flags, omits `-stdlib=libc++` and Linux ASan defaults, and avoids MSVC `/...` flags.
- **New `CMakePresets.json` Windows Presets** (existing Linux presets untouched):
  - `windows-msvc-debug`, `windows-msvc-release`, `windows-msvc-asan`
  - `windows-clang-debug`, `windows-clang-release`
  - Matching `buildPresets` and `testPresets` with `outputOnFailure: true`.

### 6.2 57-Test Suite Migration Contract
- All 57 test targets (`smoke_test` + 56 `ARGO_CORE_TESTS`) compile and pass on Windows:
  - **Toolchain Selection (`ARGO_TEST_TOOLCHAIN`)**: Integration/E2E tests honor `ARGO_TEST_TOOLCHAIN` (`msvc` / `clang` / `clang-cl`, defaulting to platform auto-discovery) so CI and developers can verify every backend against the full suite.
  - **Non-Privileged Symlink Handling**: Tests creating filesystem symlinks (e.g., symlink path-traversal test in `registry_test.cpp`) detect `ERROR_PRIVILEGE_NOT_HELD` / permission error on non-Admin Windows without Developer Mode and emit `[SKIP]` cleanly instead of failing.
  - **Portable Fixtures**: Synthetic test archives are constructed using Argo's pure C++23 `ustar`+`.gz` helper (no GNU `tar -P`); process/watch/build tests avoid POSIX-only `/bin/sh`, `/dev/null`, and hardcoded `.o`/`lib*.a`/`lib*.so` expectations.

### 6.3 GitHub Actions Windows CI Contract (`.github/workflows/ci.yml`)
Adds Windows verification jobs on `windows-latest` alongside existing `linux-clang` and `linux-clang-tsan` jobs:
1. **`windows-msvc`**: Activates VS Dev Env (`ilammy/msvc-dev-cmd` or `VsDevCmd.bat`), verifies CMake 4.1+ & Ninja, builds `windows-msvc-debug` & `windows-msvc-release`, runs `ctest --preset windows-msvc-debug` (`ARGO_TEST_TOOLCHAIN=msvc`), and self-hosts `.\build\windows-msvc-release\argo.exe build --release`.
2. **`windows-clang`**: Uses VS-bundled or installed LLVM/Clang targeting MSVC ABI, builds `windows-clang-debug`, runs `ctest --preset windows-clang-debug` (`ARGO_TEST_TOOLCHAIN=clang`), and verifies Windows Clang builds.

---

## 7. Verification & Acceptance Gates + Stage 2 Exit Gate Checklist

| Domain | Positive Verification | Negative / Adversarial Verification |
| :--- | :--- | :--- |
| **`argo-core` Win32** | >64 KiB simultaneous stdout+stderr dual-pipe capture; UTF-8 args with spaces/quotes/backslashes; Job Object cleanup; `bench --pin` affinity; `ReadDirectoryChangesW` debounced batch + `request_stop()`; `LockFileEx` reentrancy; `.old` self-upgrade; `C:\...` Makefile depfile & MSVC JSON depfile parsing. | Non-existent executable launch error; malformed CPU affinity list; invalid/corrupt MSVC JSON depfile; Windows drive-letter `C:\a\b.obj: C:\inc\x.h` must NOT split on `C:`. |
| **`argo-toml` & `argo-resolver`** | Quoted dotted headers `[target.'cfg(...)'.*]` parse & `Editor` round-trip; `cfg(...)` nested `all`/`any`/`not` evaluation; `[profile.*].crt` inheritance; MSVC `[lints.cxx]` flags; `msvc`/`clang-cl` accepted; pure C++23 `.tar.gz` extracts cleanly under both `bsdtar` and GNU `tar` with identical SHA-256; `file:///C:/...` normalization. | Unknown `cfg(...)` predicate rejected; invalid `crt = "bogus"` rejected; unknown toolchain `"unknown_tc"` rejected; synthetic `C:escape.txt`, `C:\evil.txt`, and `../escape.txt` tarballs rejected before extraction; symlink test emits `[SKIP]` on unprivileged Windows. |
| **`argo-compiler` & `argo-build`** | `MsvcToolchain`, Windows `ClangToolchain`, and `ClangClToolchain` compile C++23 `import std;`, partitions, impl units, C17 `.c`, `staticlib`, and `cdylib` (`.dll` + `.lib`); Early-Cutoff `.ifc`/`.pcm` restat skips downstream rebuilds; `@rsp` spill executes cleanly >32 KiB; `compdb` strips MSVC BMI flags; `PATH` DLL injection runs tests/bins. | Conflicting workspace `crt` fails fast; missing VS/SDK surfaces actionable install hint; `argo fuzz` on MSVC returns explicit unsupported error; `argo irim` skips LSan/TSan with clear warning. |
| **Tools, CLI, CMake & CI** | `argo new` builds unmodified on Windows & Linux; `argo completions powershell` emits valid PowerShell; `argo doctor`, `argo ide`, `argo bloat` (`.rdata`), `argo doc --open`, and `;`/`.exe` plugins work on Windows; self-host `argo build --release` passes; `windows-latest` CI green. | Unknown shell fails `completions`; missing `llvm-size`/`llvm-nm` degrades gracefully in `bloat`; OSS path-leak grep passes with zero local user path leaks. |

### Stage 2 Exit Gate Checklist
- [x] Windows directory conventions (`%ARGO_HOME%` -> `%USERPROFILE%\.argo`, `%ARGO_CACHE_DIR%` -> `%LOCALAPPDATA%\argo\cache`) and toolchain priority (`msvc -> clang -> clang-cl`) specified.
- [x] Quoted dotted TOML headers, `cfg(...)` EBNF grammar & active-target merge semantics, `[profile.*].crt`, cross-backend `[lints.cxx]` matrix, and cross-platform `scaffold.cppm` specified.
- [x] Extended `Toolchain` virtual API, `MsvcToolchain`, Windows `ClangToolchain`, `ClangClToolchain`, `compdb` sanitization, `cc_helper` `--config`, `pkg-config`/`xrepo`, and pure C++23 archive contracts specified.
- [x] CMake 4.1+ compat, Windows presets (Debug ASan off + `windows-msvc-asan`), 57-test migration (`ARGO_TEST_TOOLCHAIN`, `[SKIP]`), and `windows-latest` CI specified.
- [x] Zero stage bleed (Win32 handle/Job-Object/watcher FSMs, `ustar`+RFC 1952 `.gz` byte algorithms, `cfg(...)` AST, VS snapshot cache, and `@rsp` spilling deferred to Stage 3).
