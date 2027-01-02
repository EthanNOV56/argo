module;

#include <stdlib.h>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

export module argo.test.support;

import std;
import argo.test;
import argo.fs;
import argo.process;
import argo.process.native;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.test.support`, Layer 0)
// Shared test helpers reused across crates: thread-safe mock & recording
// ProcessRunners, symlink privilege-safe helpers, minimal project fixtures,
// CLI argument matchers, and cross-platform RAII environment variable guard.
// ---------------------------------------------------------------------------

export namespace argo::test {

// Thread-safe mock ProcessRunner for deterministic unit tests.
// Records every invoked `CommandSpec` and returns either the optional `handler`
// callback result or a configurable default `ProcessResult`.
class FakeProcessRunner final : public argo::process::ProcessRunner {
  public:
    using Handler = std::function<std::expected<argo::process::ProcessResult, std::string>(
        const argo::process::CommandSpec&)>;

    std::mutex mtx;
    int next_exit_code = 0;
    std::string default_output = {};
    std::string default_stdout = {};
    std::string default_stderr = {};
    Handler handler = {};
    std::vector<argo::process::CommandSpec> recorded = {};

    FakeProcessRunner() = default;
    FakeProcessRunner(const FakeProcessRunner&) = delete;
    FakeProcessRunner& operator=(const FakeProcessRunner&) = delete;
    FakeProcessRunner(FakeProcessRunner&&) = delete;
    FakeProcessRunner& operator=(FakeProcessRunner&&) = delete;
    ~FakeProcessRunner() override = default;

    [[nodiscard]] std::expected<argo::process::ProcessResult, std::string>
    run(const argo::process::CommandSpec& spec) override {
        Handler local_handler;
        int exit_code = 0;
        std::string out;
        std::string out_stdout;
        std::string out_stderr;
        {
            std::scoped_lock lock(mtx);
            recorded.push_back(spec);
            local_handler = handler;
            exit_code = next_exit_code;
            out = default_output;
            out_stdout = default_stdout;
            out_stderr = default_stderr;
        }
        if (local_handler) {
            return local_handler(spec);
        }
        if (out.empty() && (!out_stdout.empty() || !out_stderr.empty())) {
            out = out_stdout + out_stderr;
        }
        return argo::process::ProcessResult{exit_code, std::move(out), std::move(out_stdout),
                                            std::move(out_stderr)};
    }

    [[nodiscard]] std::size_t count() {
        std::scoped_lock lock(mtx);
        return recorded.size();
    }

    void reset() {
        std::scoped_lock lock(mtx);
        recorded.clear();
    }
};

// Thread-safe delegating wrapper around `NativeProcessRunner` that records
// every executed `CommandSpec`, captures outputs, and tracks invocation count.
class RecordingNativeRunner final : public argo::process::ProcessRunner {
  public:
    argo::process::NativeProcessRunner inner;
    std::mutex mtx;
    std::vector<argo::process::CommandSpec> recorded = {};
    std::vector<std::string> outputs = {};
    std::size_t invocations = 0;

    RecordingNativeRunner() = default;
    RecordingNativeRunner(const RecordingNativeRunner&) = delete;
    RecordingNativeRunner& operator=(const RecordingNativeRunner&) = delete;
    RecordingNativeRunner(RecordingNativeRunner&&) = delete;
    RecordingNativeRunner& operator=(RecordingNativeRunner&&) = delete;
    ~RecordingNativeRunner() override = default;

    [[nodiscard]] std::expected<argo::process::ProcessResult, std::string>
    run(const argo::process::CommandSpec& spec) override {
        {
            std::scoped_lock lock(mtx);
            recorded.push_back(spec);
            ++invocations;
        }
        auto res = inner.run(spec);
        if (res) {
            std::scoped_lock lock(mtx);
            outputs.push_back(res->output);
        }
        return res;
    }

    [[nodiscard]] std::size_t count() {
        std::scoped_lock lock(mtx);
        return invocations;
    }

    void reset() {
        std::scoped_lock lock(mtx);
        recorded.clear();
        outputs.clear();
        invocations = 0;
    }
};

// Outcome of `try_create_symlink` / `try_create_directory_symlink`, cleanly
// separating unprivileged Windows symlink skips (`ERROR_PRIVILEGE_NOT_HELD`)
// from real filesystem errors.
enum class SymlinkStatus {
    Created,
    SkippedPrivilege,
    Error,
};

struct SymlinkResult {
    SymlinkStatus status = SymlinkStatus::Error;
    std::string detail = {};

    [[nodiscard]] constexpr bool created() const noexcept {
        return status == SymlinkStatus::Created;
    }

    [[nodiscard]] constexpr bool skipped() const noexcept {
        return status == SymlinkStatus::SkippedPrivilege;
    }

    [[nodiscard]] constexpr bool ok() const noexcept {
        return status == SymlinkStatus::Created;
    }
};

[[nodiscard]] SymlinkResult try_create_symlink(const std::filesystem::path& target,
                                               const std::filesystem::path& link);

[[nodiscard]] SymlinkResult try_create_directory_symlink(const std::filesystem::path& target,
                                                         const std::filesystem::path& link);

// Creates parent directories as needed, writes `content` to `path`, and records
// the check on `ctx`. Returns true on success.
bool write_file_checked(Context& ctx, const std::filesystem::path& path, std::string_view content,
                        std::string_view label = {},
                        std::source_location loc = std::source_location::current());

// Writes a minimal self-contained Argo project (`Argo.toml` + `src/main.cpp`
// or `src/lib.cppm` / `src/lib.cpp`) without depending on `argo.cmd.scaffold`.
[[nodiscard]] std::expected<void, std::string>
write_minimal_project(const std::filesystem::path& dir, std::string_view name, bool is_lib,
                      std::string_view edition = "23");

// Pure argument-vector inspection helpers for unit testing compiler/tool invocations.
[[nodiscard]] bool has_arg(std::span<const std::string> args, std::string_view flag);
[[nodiscard]] bool has_arg_prefix(std::span<const std::string> args, std::string_view prefix);
[[nodiscard]] bool has_arg_pair(std::span<const std::string> args, std::string_view a,
                                std::string_view b);

// Cross-platform RAII guard that temporarily sets or unsets an environment
// variable (`_putenv_s` on Windows, `setenv`/`unsetenv` on POSIX) and restores
// its previous state on destruction.
class ScopedEnvVar {
  public:
    ScopedEnvVar(std::string key, std::optional<std::string> new_value)
        : key_(std::move(key)), active_(true) {
        if (const char* existing = std::getenv(key_.c_str()); existing != nullptr) {
            prev_value_ = std::string(existing);
        }
        apply(key_, new_value);
    }

    ScopedEnvVar(std::string key, std::string_view new_value)
        : ScopedEnvVar(std::move(key), std::optional<std::string>(std::string(new_value))) {}

    ScopedEnvVar(const ScopedEnvVar&) = delete;
    ScopedEnvVar& operator=(const ScopedEnvVar&) = delete;

    ScopedEnvVar(ScopedEnvVar&& other) noexcept
        : key_(std::move(other.key_)), prev_value_(std::move(other.prev_value_)),
          active_(std::exchange(other.active_, false)) {}

    ScopedEnvVar& operator=(ScopedEnvVar&& other) noexcept {
        if (this != &other) {
            restore();
            key_ = std::move(other.key_);
            prev_value_ = std::move(other.prev_value_);
            active_ = std::exchange(other.active_, false);
        }
        return *this;
    }

    ~ScopedEnvVar() noexcept { restore(); }

    void restore() noexcept {
        if (!active_) {
            return;
        }
        apply(key_, prev_value_);
        active_ = false;
    }

  private:
    static void apply(const std::string& key, const std::optional<std::string>& val) noexcept {
#ifdef _WIN32
        (void)::_putenv_s(key.c_str(), val ? val->c_str() : "");
#else
        if (val) {
            (void)::setenv(key.c_str(), val->c_str(), 1);
        } else {
            (void)::unsetenv(key.c_str());
        }
#endif
    }

    std::string key_;
    std::optional<std::string> prev_value_;
    bool active_ = false;
};

} // namespace argo::test

// ---------------------------------------------------------------------------
// Implementations
// ---------------------------------------------------------------------------

namespace argo::test {

namespace {

[[nodiscard]] SymlinkResult classify_symlink_error(const std::error_code& ec) {
    if (!ec) {
        return SymlinkResult{SymlinkStatus::Created, {}};
    }
#ifdef _WIN32
    if (ec.value() == static_cast<int>(ERROR_PRIVILEGE_NOT_HELD) ||
        ec == std::errc::operation_not_permitted || ec == std::errc::permission_denied) {
        return SymlinkResult{SymlinkStatus::SkippedPrivilege, ec.message()};
    }
#endif
    return SymlinkResult{SymlinkStatus::Error, ec.message()};
}

[[nodiscard]] std::string sanitize_module_ident(std::string_view name) {
    std::string out;
    out.reserve(name.size());
    for (const char c : name) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
            c == '_') {
            out.push_back(c);
        } else {
            out.push_back('_');
        }
    }
    if (out.empty()) {
        out = "pkg";
    }
    return out;
}

} // namespace

SymlinkResult try_create_symlink(const std::filesystem::path& target,
                                 const std::filesystem::path& link) {
    std::error_code ec;
    std::filesystem::create_symlink(target, link, ec);
    return classify_symlink_error(ec);
}

SymlinkResult try_create_directory_symlink(const std::filesystem::path& target,
                                           const std::filesystem::path& link) {
    std::error_code ec;
    std::filesystem::create_directory_symlink(target, link, ec);
    return classify_symlink_error(ec);
}

bool write_file_checked(Context& ctx, const std::filesystem::path& path, std::string_view content,
                        std::string_view label, std::source_location loc) {
    if (const auto parent = path.parent_path(); !parent.empty()) {
        if (const auto mk = argo::fs::create_directories(parent); !mk) {
            ctx.expect(false,
                       label.empty()
                           ? std::format("create parent dirs for '{}': {}", path.string(),
                                         mk.error())
                           : std::format("{}: {}", label, mk.error()),
                       loc);
            return false;
        }
    }
    const auto w = argo::fs::write_text_file(path, content);
    ctx.expect(w.has_value(),
               label.empty()
                   ? (w ? std::format("write '{}'", path.string())
                        : std::format("write '{}': {}", path.string(), w.error()))
                   : (w ? std::string(label) : std::format("{}: {}", label, w.error())),
               loc);
    return w.has_value();
}

std::expected<void, std::string> write_minimal_project(const std::filesystem::path& dir,
                                                       std::string_view name, bool is_lib,
                                                       std::string_view edition) {
    const std::string_view eff_edition = edition.empty() ? "23" : edition;
    if (auto mk = argo::fs::create_directories(dir / "src"); !mk) {
        return std::unexpected(mk.error());
    }

    const std::string manifest = std::format("[package]\n"
                                             "name = \"{}\"\n"
                                             "version = \"0.1.0\"\n"
                                             "edition = \"{}\"\n",
                                             name, eff_edition);
    if (auto w = argo::fs::write_text_file(dir / "Argo.toml", manifest); !w) {
        return std::unexpected(w.error());
    }

    const bool has_import_std = (eff_edition == "23" || eff_edition == "26");
    const bool has_modules = (has_import_std || eff_edition == "20");

    if (is_lib) {
        const std::string mod = sanitize_module_ident(name);
        if (has_import_std) {
            const std::string lib_src = std::format("export module {};\n\n"
                                                    "import std;\n\n"
                                                    "export namespace {} {{\n"
                                                    "int answer() {{ return 42; }}\n"
                                                    "}}\n",
                                                    mod, mod);
            return argo::fs::write_text_file(dir / "src" / "lib.cppm", lib_src);
        }
        if (has_modules) {
            const std::string lib_src = std::format("export module {};\n\n"
                                                    "export namespace {} {{\n"
                                                    "int answer() {{ return 42; }}\n"
                                                    "}}\n",
                                                    mod, mod);
            return argo::fs::write_text_file(dir / "src" / "lib.cppm", lib_src);
        }
        const std::string lib_src = std::format("namespace {} {{\n"
                                                "int answer() {{ return 42; }}\n"
                                                "}}\n",
                                                mod);
        return argo::fs::write_text_file(dir / "src" / "lib.cpp", lib_src);
    }

    if (has_import_std) {
        const std::string main_src = std::format("import std;\n\n"
                                                 "int main() {{\n"
                                                 "    std::println(\"hello from {}\");\n"
                                                 "    return 0;\n"
                                                 "}}\n",
                                                 name);
        return argo::fs::write_text_file(dir / "src" / "main.cpp", main_src);
    }
    const std::string main_src = std::format("#include <iostream>\n\n"
                                             "int main() {{\n"
                                             "    std::cout << \"hello from {}\\n\";\n"
                                             "    return 0;\n"
                                             "}}\n",
                                             name);
    return argo::fs::write_text_file(dir / "src" / "main.cpp", main_src);
}

bool has_arg(std::span<const std::string> args, std::string_view flag) {
    return std::ranges::find(args, flag) != args.end();
}

bool has_arg_prefix(std::span<const std::string> args, std::string_view prefix) {
    return std::ranges::any_of(args,
                               [prefix](const std::string& a) { return a.starts_with(prefix); });
}

bool has_arg_pair(std::span<const std::string> args, std::string_view a, std::string_view b) {
    for (std::size_t i = 0; i + 1 < args.size(); ++i) {
        if (args[i] == a && args[i + 1] == b) {
            return true;
        }
    }
    return false;
}

} // namespace argo::test
