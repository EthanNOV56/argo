export module argo.build.irim;

import std;
import argo.toolchain;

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

} // namespace argo::build

// ---------------------------------------------------------------------------
// Module-private helpers & implementations
// ---------------------------------------------------------------------------

namespace argo::build {

namespace {

[[nodiscard]] bool is_conflicting_irim_flag(std::string_view flag) noexcept {
    return flag.starts_with("-fsanitize=") || flag.starts_with("-fno-sanitize=") ||
           flag.starts_with("-fsanitize-recover=") || flag.starts_with("-fno-sanitize-recover") ||
           flag.starts_with("-fsanitize-address-") || flag.starts_with("-fsanitize-thread-") ||
           flag.starts_with("-ftrivial-auto-var-init=") || flag == "-fno-omit-frame-pointer" ||
           flag.starts_with("-D_LIBCPP_HARDENING_MODE");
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

} // namespace

std::vector<IrimPassConfig> build_irim_passes(const argo::toolchain::CompileOptions& base,
                                              IrimMode mode) {
    std::vector<IrimPassConfig> passes;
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

} // namespace argo::build
