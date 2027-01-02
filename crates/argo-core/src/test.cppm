module;

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <crtdbg.h>
#include <cstdlib>
#include <windows.h>
#endif

export module argo.test;

import std;

export namespace argo::test {

// Suppresses Windows GUI crash/abort/CRT assertion modal dialogs so automated
// tests and headless CI runners fail fast to stderr instead of hanging.
// Safe to call multiple times; a no-op on non-Windows platforms.
void suppress_crash_dialogs() noexcept {
#ifdef _WIN32
    static std::once_flag once;
    std::call_once(once, []() noexcept {
        ::SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
        ::_set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#ifdef _DEBUG
        ::_CrtSetReportMode(_CRT_WARN, _CRTDBG_MODE_FILE);
        ::_CrtSetReportFile(_CRT_WARN, _CRTDBG_FILE_STDERR);
        ::_CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE);
        ::_CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDERR);
        ::_CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
        ::_CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
#endif
    });
#endif
}

struct Context {
    int passed = 0;
    int failed = 0;

    Context() noexcept { suppress_crash_dialogs(); }

    void expect(bool cond, std::string_view message,
                std::source_location loc = std::source_location::current()) {
        if (cond) {
            ++passed;
        } else {
            ++failed;
            std::println(std::cerr, "FAIL {}:{} -> {}", loc.file_name(), loc.line(), message);
        }
    }

    template <typename Lhs, typename Rhs>
        requires std::equality_comparable_with<Lhs, Rhs>
    void expect_eq(const Lhs& actual, const Rhs& expected, std::string_view label = "",
                   std::source_location loc = std::source_location::current()) {
        if (actual == expected) {
            ++passed;
        } else {
            ++failed;
            if (label.empty()) {
                std::println(std::cerr, "FAIL {}:{} -> actual '{}' != expected '{}'",
                             loc.file_name(), loc.line(), actual, expected);
            } else {
                std::println(std::cerr, "FAIL {}:{} ({}) -> actual '{}' != expected '{}'",
                             loc.file_name(), loc.line(), label, actual, expected);
            }
        }
    }

    [[nodiscard]] int summary() const {
        std::println("test result: {}. {} passed; {} failed", failed == 0 ? "ok" : "FAILED", passed,
                     failed);
        return failed == 0 ? 0 : 1;
    }
};

// RAII guard for a unique temporary directory used in tests.
// Owns the directory on disk and removes it automatically on destruction.
// Non-copyable (exclusive ownership) and movable (transfers ownership).
class TempDir {
  public:
    // Factory method: creates a unique directory under the OS temp directory.
    // Returns std::unexpected with an error message on failure (constructors
    // cannot return std::expected, so fallible creation uses a static factory).
    [[nodiscard]] static std::expected<TempDir, std::string> create(std::string_view prefix);

    // Destructor must never throw; silently removes the owned directory if non-empty.
    ~TempDir() noexcept;

    // Disallow copying: two TempDir instances must never own the same path.
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;

    // Allow moving: transfers directory ownership and leaves `other` empty
    // so `other`'s destructor becomes a no-op.
    TempDir(TempDir&& other) noexcept;
    TempDir& operator=(TempDir&& other) noexcept;

    // Read-only borrow of the owned directory path.
    [[nodiscard]] const std::filesystem::path& path() const noexcept;

  private:
    // Private constructor enforces the invariant: every valid TempDir was
    // created through `create()` and already exists on disk.
    explicit TempDir(std::filesystem::path dir) noexcept;

    std::filesystem::path dir_;
};

// ---------------------------------------------------------------------------
// TempDir implementation
// ---------------------------------------------------------------------------

TempDir::TempDir(std::filesystem::path dir) noexcept : dir_(std::move(dir)) {}

std::expected<TempDir, std::string> TempDir::create(std::string_view prefix) {
    std::error_code ec;
    const auto base = std::filesystem::temp_directory_path(ec);
    if (ec) {
        return std::unexpected(std::format("failed to get temp dir: {}", ec.message()));
    }
    std::random_device rd;
    const auto name = std::format("argo-test-{}-{:x}", prefix, rd());
    auto dir = base / name;
    std::filesystem::create_directories(dir, ec);
    if (ec) {
        return std::unexpected(std::format("failed to create {}: {}", dir.string(), ec.message()));
    }
    return TempDir(std::move(dir));
}

TempDir::~TempDir() noexcept {
    if (!dir_.empty()) {
        std::error_code ec;
        std::filesystem::remove_all(dir_, ec);
    }
}

TempDir::TempDir(TempDir&& other) noexcept : dir_(std::exchange(other.dir_, {})) {}

TempDir& TempDir::operator=(TempDir&& other) noexcept {
    if (this != &other) {
        if (!dir_.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(dir_, ec);
        }
        dir_ = std::exchange(other.dir_, {});
    }
    return *this;
}

const std::filesystem::path& TempDir::path() const noexcept {
    return dir_;
}

} // namespace argo::test

namespace {
struct AutoSuppressCrashDialogs {
    AutoSuppressCrashDialogs() noexcept { argo::test::suppress_crash_dialogs(); }
};
[[maybe_unused]] const AutoSuppressCrashDialogs kAutoSuppressCrashDialogs{};
} // namespace
