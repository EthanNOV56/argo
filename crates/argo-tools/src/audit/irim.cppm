export module argo.build.irim;

import std;
import argo.toolchain;
import argo.toolchain.vs_env;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.build.irim`)
// Strict dynamic safety-verification passes (`argo irim` — Miri-like
// sanitizer & hardening matrix for C++23 projects).
// ---------------------------------------------------------------------------

export namespace argo::build {

enum class IrimMode {
    StrictAsanUbsan,
    Tsan,
    Both,
};

struct IrimPassConfig {
    std::string name;
    std::string target_subdir;
    argo::toolchain::CompileOptions opts;
    std::map<std::string, std::string, std::less<>> env;
};

// Constructs isolated sanitizer pass configurations derived from `base`:
// - Strips any conflicting `-fsanitize=...` / hardening flags from `base`
// - Injects strict ASan+UBSan+LSan+hardening flags and `ASAN_OPTIONS` for
//   `StrictAsanUbsan`, and ThreadSanitizer + hardening flags for `Tsan`
// - Isolates build artifacts under `irim-asan` and `irim-tsan` target subdirs
[[nodiscard]] std::vector<IrimPassConfig>
build_irim_passes(const argo::toolchain::CompileOptions& base, IrimMode mode);

// Platform- and toolchain-aware overload:
// - When `is_windows == false`: emits the full Unix ASan+UBSan+LSan and/or TSan passes
//   (100% identical to the 2-argument overload).
// - When `is_windows == true`:
//   - `toolchain_id == "msvc"`: emits MSVC ASan (`/fsanitize=address`, stripping
//     conflicting sanitizer and `/RTC*` flags, `name = "asan"`, `target_subdir = "irim-asan"`)
//     for `StrictAsanUbsan`/`Both`, and empty passes for `Tsan`.
//   - `toolchain_id == "clang"` or `"clang-cl"` (or other Windows toolchain): emits
//     Windows ASan+UBSan pass (omitting unsupported `-fsanitize=leak` and libc++
//     `_LIBCPP_HARDENING_MODE`) for `StrictAsanUbsan`/`Both`, and empty passes for `Tsan`.
[[nodiscard]] std::vector<IrimPassConfig>
build_irim_passes(const argo::toolchain::CompileOptions& base, IrimMode mode,
                  std::string_view toolchain_id, bool is_windows);

// Returns human-readable skip/unsupported notes for `(mode, toolchain_id, is_windows)`
// (empty on Unix where all strict passes are supported).
[[nodiscard]] std::vector<std::string>
irim_skip_notes(IrimMode mode, std::string_view toolchain_id, bool is_windows);

// Validates that the MSVC AddressSanitizer runtime library is present in `vs`
// before compiling any translation unit under `argo irim --toolchain msvc`.
// Returns the discovered library path, or an actionable error message if absent.
[[nodiscard]] std::expected<std::filesystem::path, std::string>
check_msvc_asan_runtime(const argo::toolchain::VsEnv& vs);

} // namespace argo::build

// ---------------------------------------------------------------------------
// Module-private helpers & implementations
// ---------------------------------------------------------------------------

namespace argo::build {

namespace {

[[nodiscard]] bool is_msvc_rtc_flag(std::string_view flag) noexcept {
    if (flag.size() < 5 || (flag[0] != '/' && flag[0] != '-')) {
        return false;
    }
    const std::string_view prefix = flag.substr(1, 3);
    if (prefix != "RTC" && prefix != "rtc") {
        return false;
    }
    for (const char c : flag.substr(4)) {
        if (c != '1' && c != 'c' && c != 's' && c != 'u') {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool is_conflicting_irim_flag(std::string_view flag) noexcept {
    return flag.starts_with("-fsanitize=") || flag.starts_with("-fno-sanitize=") ||
           flag.starts_with("-fsanitize-recover=") || flag.starts_with("-fno-sanitize-recover") ||
           flag.starts_with("-fsanitize-address-") || flag.starts_with("-fsanitize-thread-") ||
           flag.starts_with("/fsanitize=") || flag.starts_with("/fno-sanitize=") ||
           flag.starts_with("/fsanitize-address-") ||
           flag.starts_with("-ftrivial-auto-var-init=") || flag == "-fno-omit-frame-pointer" ||
           flag == "/Oy-" || flag == "-Oy-" || flag.starts_with("-D_LIBCPP_HARDENING_MODE") ||
           flag.starts_with("/D_LIBCPP_HARDENING_MODE") || is_msvc_rtc_flag(flag);
}

[[nodiscard]] argo::toolchain::CompileOptions
sanitize_base_options(const argo::toolchain::CompileOptions& base) {
    argo::toolchain::CompileOptions opts = base;
    opts.debug = true;

    std::vector<std::string> clean_flags;
    clean_flags.reserve(base.flags.size());
    for (const auto& flag : base.flags) {
        if (!is_conflicting_irim_flag(flag)) {
            clean_flags.push_back(flag);
        }
    }
    opts.flags = std::move(clean_flags);

    std::vector<std::string> clean_defines;
    clean_defines.reserve(base.defines.size());
    for (const auto& def : base.defines) {
        if (!def.starts_with("_LIBCPP_HARDENING_MODE")) {
            clean_defines.push_back(def);
        }
    }
    opts.defines = std::move(clean_defines);
    return opts;
}

[[nodiscard]] IrimPassConfig make_asan_ubsan_pass(const argo::toolchain::CompileOptions& base) {
    auto opts = sanitize_base_options(base);
    opts.flags.push_back("-fsanitize=address,undefined,leak,float-divide-by-zero,"
                         "implicit-conversion");
    opts.flags.push_back("-fno-sanitize-recover=all");
    opts.flags.push_back("-fsanitize-address-use-after-scope");
    opts.flags.push_back("-fno-omit-frame-pointer");
    opts.flags.push_back("-ftrivial-auto-var-init=pattern");
    opts.flags.push_back("-D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_EXTENSIVE");

    std::map<std::string, std::string, std::less<>> env;
    env.emplace("ASAN_OPTIONS", "detect_stack_use_after_return=1:strict_string_checks=1:"
                                "check_initialization_order=1:strict_init_order=1");

    return IrimPassConfig{
        .name = "asan-ubsan",
        .target_subdir = "irim-asan",
        .opts = std::move(opts),
        .env = std::move(env),
    };
}

[[nodiscard]] IrimPassConfig make_tsan_pass(const argo::toolchain::CompileOptions& base) {
    auto opts = sanitize_base_options(base);
    opts.flags.push_back("-fsanitize=thread");
    opts.flags.push_back("-fno-sanitize-recover=all");
    opts.flags.push_back("-fno-omit-frame-pointer");
    opts.flags.push_back("-D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_EXTENSIVE");

    return IrimPassConfig{
        .name = "tsan",
        .target_subdir = "irim-tsan",
        .opts = std::move(opts),
        .env = {},
    };
}

[[nodiscard]] IrimPassConfig
make_windows_msvc_asan_pass(const argo::toolchain::CompileOptions& base) {
    auto opts = sanitize_base_options(base);
    opts.flags.emplace_back("/fsanitize=address");
    if (std::ranges::find(opts.link_flags, "/INCREMENTAL:NO") == opts.link_flags.end()) {
        opts.link_flags.emplace_back("/INCREMENTAL:NO");
    }

    std::map<std::string, std::string, std::less<>> env;
    env.emplace("ASAN_OPTIONS", "detect_stack_use_after_return=1:strict_string_checks=1:"
                                "check_initialization_order=1:strict_init_order=1");

    return IrimPassConfig{
        .name = "asan",
        .target_subdir = "irim-asan",
        .opts = std::move(opts),
        .env = std::move(env),
    };
}

[[nodiscard]] bool is_windows_debug_crt_flag(std::string_view flag) noexcept {
    return flag == "/MDd" || flag == "-MDd" || flag == "/MTd" || flag == "-MTd" ||
           flag == "-fms-runtime-lib=dll_dbg" || flag == "-fms-runtime-lib=static_dbg";
}

[[nodiscard]] bool has_define_key(const argo::toolchain::CompileOptions& opts,
                                  std::string_view key) noexcept {
    for (const auto& def : opts.defines) {
        if (def == key || (def.starts_with(key) && def[key.size()] == '=')) {
            return true;
        }
    }
    for (const auto& fl : opts.flags) {
        if (fl.size() > 2 && (fl.starts_with("-D") || fl.starts_with("/D"))) {
            const std::string_view body = std::string_view(fl).substr(2);
            if (body == key || (body.starts_with(key) && body[key.size()] == '=')) {
                return true;
            }
        }
    }
    return false;
}

[[nodiscard]] IrimPassConfig
make_windows_clang_asan_ubsan_pass(const argo::toolchain::CompileOptions& base,
                                   bool is_clang_cl) {
    auto opts = sanitize_base_options(base);
    // LLVM/Clang AddressSanitizer on Windows does not support debug CRT runtimes
    // (`/MDd` / `/MTd` / `-fms-runtime-lib=dll_dbg` / `static_dbg`); strip debug CRT
    // flags and pin the corresponding release CRT uniformly across std.ixx, user TUs,
    // and link invocations.
    std::erase_if(opts.flags, [](const std::string& f) { return is_windows_debug_crt_flag(f); });
    const bool is_static_crt = (opts.crt == "static");
    if (!is_static_crt) {
        opts.crt = "dynamic";
    }
    if (is_clang_cl) {
        if (!argo::toolchain::detail::has_explicit_msvc_crt_flag(opts.flags)) {
            opts.flags.emplace_back(is_static_crt ? "/MT" : "/MD");
        }
    } else {
        if (!argo::toolchain::detail::has_explicit_clang_ms_runtime_flag(opts.flags)) {
            opts.flags.emplace_back(is_static_crt ? "-fms-runtime-lib=static"
                                                  : "-fms-runtime-lib=dll");
        }
    }
    // MSVC STL 14.50+ emits `#pragma comment(lib, "stl_asan")` under Clang ASan unless
    // `_DISABLE_STL_ANNOTATION` is defined, which fails when Visual Studio's optional
    // MSVC AddressSanitizer component (`stl_asan.lib`) is not installed.
    if (!has_define_key(opts, "_DISABLE_STL_ANNOTATION") &&
        !has_define_key(opts, "_ENABLE_STL_ANNOTATION_ON_UNSUPPORTED_PLATFORMS")) {
        opts.defines.emplace_back("_DISABLE_STL_ANNOTATION");
    }

    // Omit `implicit-conversion` under MSVC STL: MSVC's `xcharconv_ryu.h` triggers
    // false-positive `implicit-conversion` UBSan aborts on non-zero floating-point
    // `std::format` / `std::to_chars`.
    opts.flags.emplace_back("-fsanitize=address,undefined,float-divide-by-zero");
    opts.flags.emplace_back("-fno-sanitize-recover=all");
    opts.flags.emplace_back("-fsanitize-address-use-after-scope");
    opts.flags.emplace_back(is_clang_cl ? "/Oy-" : "-fno-omit-frame-pointer");
    opts.flags.emplace_back("-ftrivial-auto-var-init=pattern");

    std::map<std::string, std::string, std::less<>> env;
    env.emplace("ASAN_OPTIONS", "detect_stack_use_after_return=1:strict_string_checks=1:"
                                "check_initialization_order=1:strict_init_order=1");

    return IrimPassConfig{
        .name = "asan-ubsan",
        .target_subdir = "irim-asan",
        .opts = std::move(opts),
        .env = std::move(env),
    };
}

} // namespace

std::vector<IrimPassConfig> build_irim_passes(const argo::toolchain::CompileOptions& base,
                                              IrimMode mode) {
    return build_irim_passes(base, mode, "", /*is_windows=*/false);
}

std::vector<IrimPassConfig> build_irim_passes(const argo::toolchain::CompileOptions& base,
                                              IrimMode mode, std::string_view toolchain_id,
                                              bool is_windows) {
    std::vector<IrimPassConfig> passes;
    if (!is_windows) {
        switch (mode) {
        case IrimMode::StrictAsanUbsan:
            passes.push_back(make_asan_ubsan_pass(base));
            break;
        case IrimMode::Tsan:
            passes.push_back(make_tsan_pass(base));
            break;
        case IrimMode::Both:
            passes.reserve(2);
            passes.push_back(make_asan_ubsan_pass(base));
            passes.push_back(make_tsan_pass(base));
            break;
        }
        return passes;
    }

    // Windows: TSan is unsupported across all Windows toolchains.
    if (mode == IrimMode::Tsan) {
        return passes;
    }

    if (toolchain_id == "msvc") {
        passes.push_back(make_windows_msvc_asan_pass(base));
    } else {
        passes.push_back(
            make_windows_clang_asan_ubsan_pass(base, /*is_clang_cl=*/toolchain_id == "clang-cl"));
    }
    return passes;
}

std::vector<std::string> irim_skip_notes(IrimMode mode, std::string_view toolchain_id,
                                         bool is_windows) {
    std::vector<std::string> notes;
    if (!is_windows) {
        return notes;
    }

    if (mode == IrimMode::Tsan) {
        notes.emplace_back(
            "ThreadSanitizer (TSan) is unsupported on Windows; skipping TSan pass");
        return notes;
    }

    if (toolchain_id == "msvc") {
        if (mode == IrimMode::Both) {
            notes.emplace_back("UBSan, LeakSanitizer (LSan), and ThreadSanitizer (TSan) are "
                               "unavailable on MSVC Windows and were skipped (running MSVC "
                               "/fsanitize=address only)");
        } else {
            notes.emplace_back("UBSan and LeakSanitizer (LSan) are unavailable on MSVC Windows "
                               "and were skipped (running MSVC /fsanitize=address only)");
        }
    } else {
        if (mode == IrimMode::Both) {
            notes.emplace_back("LeakSanitizer (LSan) and ThreadSanitizer (TSan) are unavailable "
                               "on Windows and were skipped (running ASan+UBSan without "
                               "implicit-conversion under MSVC STL)");
        } else {
            notes.emplace_back("LeakSanitizer (LSan) is unavailable on Windows and was skipped "
                               "(running ASan+UBSan without implicit-conversion under MSVC STL)");
        }
    }
    return notes;
}

std::expected<std::filesystem::path, std::string>
check_msvc_asan_runtime(const argo::toolchain::VsEnv& vs) {
    if (auto found = argo::toolchain::find_msvc_asan_runtime(vs)) {
        return *found;
    }
    const std::string lib_name = argo::toolchain::msvc_asan_runtime_lib_name(vs.arch);
    return std::unexpected(std::format(
        "MSVC C++ AddressSanitizer runtime ('{}') was not found in the active Visual Studio "
        "toolset; install the \"C++ AddressSanitizer\" component in Visual Studio Installer, "
        "or run 'argo irim --toolchain clang-cl'.",
        lib_name));
}

} // namespace argo::build
