export module argo.toolchain.test_support;

import std;
import argo.process;
import argo.toolchain;
import argo.toolchain.msvc;
import argo.toolchain.clang_cl;
import argo.toolchain.gcc;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.toolchain.test_support`, Layer 1)
// Single source of truth for E2E test toolchain discovery (`ARGO_TEST_TOOLCHAIN`)
// and canonical mocked `ClangToolchain` fixtures.
// ---------------------------------------------------------------------------

export namespace argo::test {

// Discovers the host C++23 toolchain for E2E tests, honoring `ARGO_TEST_TOOLCHAIN`:
// - Windows: `msvc` (default), `clang`, `clang-cl` / `clang_cl`
// - POSIX:   `clang` (default), `gcc`
[[nodiscard]] std::expected<std::unique_ptr<argo::toolchain::Toolchain>, std::string>
discover_test_toolchain(argo::process::ProcessRunner& runner, bool use_global_std_cache = true);

// Returns a canonical dummy `ClangToolchain` for fast mocked unit tests.
[[nodiscard]] argo::toolchain::ClangToolchain make_fake_clang_toolchain();

} // namespace argo::test

// ---------------------------------------------------------------------------
// Implementations
// ---------------------------------------------------------------------------

namespace argo::test {

std::expected<std::unique_ptr<argo::toolchain::Toolchain>, std::string>
discover_test_toolchain(argo::process::ProcessRunner& runner, bool use_global_std_cache) {
    std::string requested;
    if (const char* env = std::getenv("ARGO_TEST_TOOLCHAIN"); env != nullptr) {
        requested = env;
    }
#ifdef _WIN32
    if (requested.empty()) {
        requested = "msvc";
    }
    if (requested == "msvc") {
        auto cfg = argo::toolchain::discover_msvc_config(runner);
        if (!cfg) {
            return std::unexpected(cfg.error());
        }
        cfg->use_global_std_cache = use_global_std_cache;
        return std::make_unique<argo::toolchain::MsvcToolchain>(std::move(*cfg));
    }
    if (requested == "clang-cl" || requested == "clang_cl") {
        auto cfg = argo::toolchain::discover_clang_cl_config(runner);
        if (!cfg) {
            return std::unexpected(cfg.error());
        }
        cfg->use_global_std_cache = use_global_std_cache;
        return std::make_unique<argo::toolchain::ClangClToolchain>(std::move(*cfg));
    }
    if (requested == "clang") {
        auto cfg = argo::toolchain::discover_clang_config();
        if (!cfg) {
            return std::unexpected(cfg.error());
        }
        cfg->use_global_std_cache = use_global_std_cache;
        return std::make_unique<argo::toolchain::ClangToolchain>(std::move(*cfg));
    }
    return std::unexpected("unsupported ARGO_TEST_TOOLCHAIN: " + requested);
#else
    (void)runner;
    if (requested.empty() || requested == "clang") {
        auto cfg = argo::toolchain::discover_clang_config();
        if (!cfg) {
            return std::unexpected(cfg.error());
        }
        cfg->use_global_std_cache = use_global_std_cache;
        return std::make_unique<argo::toolchain::ClangToolchain>(std::move(*cfg));
    }
    if (requested == "gcc") {
        auto cfg = argo::toolchain::discover_gcc_config();
        if (!cfg) {
            return std::unexpected(cfg.error());
        }
        cfg->use_global_std_cache = use_global_std_cache;
        return std::make_unique<argo::toolchain::GccToolchain>(std::move(*cfg));
    }
    return std::unexpected("unsupported ARGO_TEST_TOOLCHAIN on POSIX: " + requested);
#endif
}

argo::toolchain::ClangToolchain make_fake_clang_toolchain() {
    return argo::toolchain::ClangToolchain(argo::toolchain::ClangConfig{
        "clang++-21",
        "/usr/lib/llvm-21/share/libc++/v1/std.cppm",
        "",
        false,
    });
}

} // namespace argo::test
