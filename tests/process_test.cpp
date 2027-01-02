#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <fcntl.h>
#include <io.h>
#include <stdio.h>
#include <windows.h>
#endif

import std;
import argo.test;
import argo.process;
import argo.process.native;
import argo.process.posix;

static_assert(std::is_same_v<argo::process::PosixProcessRunner, argo::process::NativeProcessRunner>);

namespace {

#ifdef _WIN32
int run_windows_helper(int argc, char* argv[]) {
    const std::string_view mode = argv[1];
    (void)::_setmode(::_fileno(stdout), _O_BINARY);
    (void)::_setmode(::_fileno(stderr), _O_BINARY);

    if (mode == "--helper-echo") {
        for (int i = 2; i < argc; ++i) {
            if (i > 2) {
                std::cout.put('|');
            }
            std::cout << argv[i];
        }
        std::cout.flush();
        return 0;
    }
    if (mode == "--helper-env") {
        for (int i = 2; i < argc; ++i) {
            if (i > 2) {
                std::cout.put('|');
            }
            const char* val = std::getenv(argv[i]);
            if (val != nullptr) {
                std::cout << val;
            }
        }
        std::cout.flush();
        return 0;
    }
    if (mode == "--helper-cwd") {
        std::error_code ec;
        std::cout << std::filesystem::current_path(ec).string();
        std::cout.flush();
        return ec ? 1 : 0;
    }
    if (mode == "--helper-pipes") {
        std::cout << "out-1\nout-2\n";
        std::cout.flush();
        std::cerr << "err-1\nerr-2\n";
        std::cerr.flush();
        return 0;
    }
    if (mode == "--helper-big-err-first") {
        constexpr std::size_t kBytes = 131'072;
        const std::string ebuf(kBytes, 'E');
        const std::string obuf(kBytes, 'O');
        std::cerr.write(ebuf.data(), static_cast<std::streamsize>(ebuf.size()));
        std::cerr.flush();
        std::cout.write(obuf.data(), static_cast<std::streamsize>(obuf.size()));
        std::cout.flush();
        return 0;
    }
    if (mode == "--helper-big-out-first") {
        constexpr std::size_t kBytes = 131'072;
        const std::string obuf(kBytes, 'O');
        const std::string ebuf(kBytes, 'E');
        std::cout.write(obuf.data(), static_cast<std::streamsize>(obuf.size()));
        std::cout.flush();
        std::cerr.write(ebuf.data(), static_cast<std::streamsize>(ebuf.size()));
        std::cerr.flush();
        return 0;
    }
    if (mode == "--helper-affinity") {
        DWORD_PTR proc_mask = 0;
        DWORD_PTR sys_mask = 0;
        if (::GetProcessAffinityMask(::GetCurrentProcess(), &proc_mask, &sys_mask) == 0) {
            return 2;
        }
        std::cout << static_cast<std::uint64_t>(proc_mask);
        std::cout.flush();
        return 0;
    }
    return 99;
}
#endif

} // namespace

int main(int argc, char* argv[]) {
#ifdef _WIN32
    if (argc >= 2 && std::string_view(argv[1]).starts_with("--helper-")) {
        return run_windows_helper(argc, argv);
    }
    const std::string self_exe = (argc >= 1 && argv[0] != nullptr) ? std::string(argv[0]) : "";
#else
    (void)argc;
    (void)argv;
#endif

    argo::test::Context ctx;

    // 1. shell_quote & win32_quote_arg
    ctx.expect_eq(argo::process::shell_quote("clang++-21"), std::string("clang++-21"),
                  "safe bare arg stays unquoted");
    ctx.expect_eq(argo::process::shell_quote("-fmodule-file=std=/tmp/std.pcm"),
                  std::string("-fmodule-file=std=/tmp/std.pcm"),
                  "module flag with = and / stays unquoted");
    ctx.expect_eq(argo::process::shell_quote(""), std::string("''"),
                  "empty string becomes single quotes");
    ctx.expect_eq(argo::process::shell_quote("hello world"), std::string("'hello world'"),
                  "spaces get single-quoted");
    ctx.expect_eq(argo::process::shell_quote("it's $HOME; rm -rf /"),
                  std::string("'it'\\''s $HOME; rm -rf /'"),
                  "single quote and shell metacharacters are safely escaped");

    ctx.expect_eq(argo::process::win32_quote_arg("cl.exe"), std::string("cl.exe"),
                  "win32 bare arg stays unquoted");
    ctx.expect_eq(argo::process::win32_quote_arg(""), std::string(R"("")"),
                  "win32 empty arg becomes empty quotes");
    ctx.expect_eq(argo::process::win32_quote_arg("C:\\Program Files\\LLVM\\bin\\clang++.exe"),
                  std::string(R"("C:\Program Files\LLVM\bin\clang++.exe")"),
                  "win32 path with spaces gets double-quoted");
    ctx.expect_eq(argo::process::win32_quote_arg(R"(C:\My Dir\)"),
                  std::string(R"("C:\My Dir\\")"),
                  "win32 trailing backslash before closing quote is doubled");
    ctx.expect_eq(argo::process::win32_quote_arg(R"(a\"b)"),
                  std::string(R"("a\\\"b")"),
                  "win32 backslash before embedded quote is doubled plus escape");

    // 2. join_shell_command & join_win32_command
    {
        const std::vector<std::string> empty;
        ctx.expect_eq(argo::process::join_shell_command(empty), std::string(""),
                      "empty args joins to empty string");
        ctx.expect_eq(argo::process::join_win32_command(empty), std::string(""),
                      "empty win32 args joins to empty string");

        const std::vector<std::string> args = {"clang++-21", "-o", "my app", "src/main.cpp"};
        ctx.expect_eq(argo::process::join_shell_command(args),
                      std::string("clang++-21 -o 'my app' src/main.cpp"),
                      "joins args with quoting only where needed");
        ctx.expect_eq(argo::process::join_win32_command(args),
                      std::string("clang++-21 -o \"my app\" src/main.cpp"),
                      "joins win32 args with double quotes only where needed");
    }

    // 3. StdSystemRunner basic execution
    {
        argo::process::StdSystemRunner runner;

        const auto empty_res = runner.run(argo::process::CommandSpec{{}, std::nullopt});
        ctx.expect(!empty_res.has_value(), "empty command is rejected");

#ifdef _WIN32
        const auto ok_res =
            runner.run(argo::process::CommandSpec{{"cmd.exe", "/d", "/c", "exit 0"}, std::nullopt});
        ctx.expect(ok_res.has_value(), "`cmd /c exit 0` launches cleanly");
        if (ok_res) {
            ctx.expect_eq(ok_res->exit_code, 0, "`cmd /c exit 0` returns exit code 0");
        }

        const auto fail_res =
            runner.run(argo::process::CommandSpec{{"cmd.exe", "/d", "/c", "exit 1"}, std::nullopt});
        ctx.expect(fail_res.has_value(), "`cmd /c exit 1` launches cleanly");
        if (fail_res) {
            ctx.expect_eq(fail_res->exit_code, 1, "`cmd /c exit 1` returns exit code 1");
        }

        const auto code42 = runner.run(
            argo::process::CommandSpec{{"cmd.exe", "/d", "/c", "exit 42"}, std::nullopt});
        ctx.expect(code42.has_value(), "`cmd /c exit 42` launches cleanly");
        if (code42) {
            ctx.expect_eq(code42->exit_code, 42,
                          "Windows StdSystemRunner decodes exit code directly without bit shift");
        }
#else
        const auto ok_res = runner.run(argo::process::CommandSpec{{"true"}, std::nullopt});
        ctx.expect(ok_res.has_value(), "`true` launches cleanly");
        if (ok_res) {
            ctx.expect_eq(ok_res->exit_code, 0, "`true` returns exit code 0");
        }

        const auto fail_res = runner.run(argo::process::CommandSpec{{"false"}, std::nullopt});
        ctx.expect(fail_res.has_value(), "`false` launches cleanly");
        if (fail_res) {
            ctx.expect_eq(fail_res->exit_code, 1, "`false` returns exit code 1");
        }
#endif
    }

    // 4. NativeProcessRunner: direct spawn, stdout+stderr capture, no shell injection
    {
        argo::process::NativeProcessRunner native;

#ifdef _WIN32
        const auto echoed = native.run(argo::process::CommandSpec{
            {self_exe, "--helper-echo", "hello %PATH%; $HOME & world", R"(quote "here" and \end\)"},
            std::nullopt,
            /*capture_output=*/true});
        ctx.expect(echoed.has_value(), "win32 helper echo succeeds");
        if (echoed) {
            ctx.expect_eq(echoed->exit_code, 0, "win32 helper echo exit code 0");
            ctx.expect_eq(echoed->output,
                          std::string(R"(hello %PATH%; $HOME & world|quote "here" and \end\)"),
                          "win32 CreateProcessW preserves literal argv with spaces/quotes/metachars");
        }

        // Verify working_dir works cleanly on Windows
        auto tmp_cwd = argo::test::TempDir::create("proc-cwd");
        ctx.expect(tmp_cwd.has_value(), "created temp dir for cwd test");
        if (tmp_cwd) {
            argo::process::CommandSpec cwd_spec;
            cwd_spec.args = {self_exe, "--helper-cwd"};
            cwd_spec.working_dir = tmp_cwd->path();
            cwd_spec.capture_output = true;
            const auto cwd_res = native.run(cwd_spec);
            ctx.expect(cwd_res.has_value() && cwd_res->exit_code == 0,
                       "win32 working_dir spawn succeeds");
            if (cwd_res) {
                std::error_code ec1, ec2;
                const auto got = std::filesystem::weakly_canonical(cwd_res->output, ec1);
                const auto want = std::filesystem::weakly_canonical(tmp_cwd->path(), ec2);
                ctx.expect(got == want, "child working directory matches CommandSpec::working_dir");
            }
        }
#else
        const auto echoed = native.run(argo::process::CommandSpec{
            {"echo", "hello $HOME; world"}, std::nullopt, /*capture_output=*/true});
        ctx.expect(echoed.has_value(), "posix echo succeeds");
        if (echoed) {
            ctx.expect_eq(echoed->exit_code, 0, "posix echo exit code 0");
            ctx.expect_eq(echoed->output, std::string("hello $HOME; world\n"),
                          "posix echo captures literal output without shell expansion");
        }
#endif

        const auto missing = native.run(argo::process::CommandSpec{
            {"__nonexistent_argo_binary_xyz__"}, std::nullopt, /*capture_output=*/true});
        ctx.expect(!missing.has_value(), "NativeProcessRunner fails cleanly on nonexistent binary");
    }

    // 5. NativeProcessRunner: thread-safe isolated env_overrides (never mutates parent environ)
    {
        argo::process::NativeProcessRunner native;

        argo::process::CommandSpec spec;
#ifdef _WIN32
        spec.args = {self_exe, "--helper-env", "ARGO_TEST_ENV_A", "ARGO_TEST_ENV_B"};
#else
        spec.args = {"/bin/sh", "-c", R"(printf '%s|%s' "$ARGO_TEST_ENV_A" "$ARGO_TEST_ENV_B")"};
#endif
        spec.capture_output = true;
        spec.env_overrides = {
            {"ARGO_TEST_ENV_A", "alpha_value"},
            {"ARGO_TEST_ENV_B", "k=v with spaces"},
        };

        const auto res = native.run(spec);
        ctx.expect(res.has_value(), "env_overrides command succeeds");
        if (res) {
            ctx.expect_eq(res->exit_code, 0, "env_overrides exit code 0");
            ctx.expect_eq(res->output, std::string("alpha_value|k=v with spaces"),
                          "child receives exact isolated env_overrides");
        }
        ctx.expect(std::getenv("ARGO_TEST_ENV_A") == nullptr,
                   "parent process environ is not mutated by env_overrides");

#ifdef _WIN32
        // Verify case-insensitive env key merge on Windows (overriding `comspec` / `COMSPEC`
        // or overriding a lowercase key read via uppercase).
        argo::process::CommandSpec ci_spec;
        ci_spec.args = {self_exe, "--helper-env", "ARGO_CI_KEY"};
        ci_spec.capture_output = true;
        ci_spec.env_overrides = {{"argo_ci_key", "case_insensitive_ok"}};
        const auto ci_res = native.run(ci_spec);
        ctx.expect(ci_res.has_value() && ci_res->exit_code == 0,
                   "win32 case-insensitive env override succeeds");
        if (ci_res) {
            ctx.expect_eq(ci_res->output, std::string("case_insensitive_ok"),
                          "win32 child resolves overridden env key case-insensitively");
        }
#endif

        // Concurrent threads with distinct env_overrides must stay isolated.
        constexpr std::size_t kThreads = 4;
        std::array<std::string, kThreads> thread_outputs;
        {
            std::vector<std::jthread> workers;
            workers.reserve(kThreads);
            for (std::size_t idx = 0; idx < kThreads; ++idx) {
                workers.emplace_back([&native, &thread_outputs, idx
#ifdef _WIN32
                                      ,
                                      &self_exe
#endif
                ]() {
                    argo::process::CommandSpec tspec;
#ifdef _WIN32
                    tspec.args = {self_exe, "--helper-env", "ARGO_CONCURRENT_ID"};
#else
                    tspec.args = {"/bin/sh", "-c", R"(printf '%s' "$ARGO_CONCURRENT_ID")"};
#endif
                    tspec.capture_output = true;
                    tspec.env_overrides = {{"ARGO_CONCURRENT_ID", std::format("worker-{}", idx)}};
                    if (const auto r = native.run(tspec); r && r->exit_code == 0) {
                        thread_outputs[idx] = r->output;
                    }
                });
            }
        }
        for (std::size_t idx = 0; idx < kThreads; ++idx) {
            ctx.expect_eq(thread_outputs[idx], std::format("worker-{}", idx),
                          "concurrent env_overrides stay isolated per child");
        }
    }

    // 6. NativeProcessRunner: capture_stderr_separately splits stdout and stderr
    {
        argo::process::NativeProcessRunner native;

        argo::process::CommandSpec spec;
#ifdef _WIN32
        spec.args = {self_exe, "--helper-pipes"};
#else
        spec.args = {"/bin/sh", "-c", R"(printf 'out-1\nout-2\n'; printf 'err-1\nerr-2\n' >&2)"};
#endif
        spec.capture_stderr_separately = true;

        const auto res = native.run(spec);
        ctx.expect(res.has_value(), "separate capture succeeds");
        if (res) {
            ctx.expect_eq(res->exit_code, 0, "separate capture exit code 0");
            ctx.expect_eq(res->stdout_output, std::string("out-1\nout-2\n"),
                          "stdout_output captures only stdout");
            ctx.expect_eq(res->stderr_output, std::string("err-1\nerr-2\n"),
                          "stderr_output captures only stderr");
            ctx.expect_eq(res->output, std::string("out-1\nout-2\nerr-1\nerr-2\n"),
                          "combined output concatenates stdout + stderr");
        }
    }

    // 7. NativeProcessRunner: >64 KiB dual-pipe non-deadlock test (both orderings)
    {
        argo::process::NativeProcessRunner native;
        constexpr std::size_t kBytes = 131'072; // 128 KiB > 64 KiB OS default pipe capacity

        // Child fills stderr first (>64 KiB) then stdout (>64 KiB): would deadlock any
        // implementation that drains stdout sequentially before stderr.
        argo::process::CommandSpec err_first;
#ifdef _WIN32
        err_first.args = {self_exe, "--helper-big-err-first"};
#else
        err_first.args = {
            "/bin/sh",
            "-c",
            "head -c 131072 /dev/zero | tr '\\0' 'E' >&2; head -c 131072 /dev/zero | tr '\\0' 'O'",
        };
#endif
        err_first.capture_stderr_separately = true;

        const auto r1 = native.run(err_first);
        ctx.expect(r1.has_value(), "128 KiB stderr-first dual-pipe completes without deadlock");
        if (r1) {
            ctx.expect_eq(r1->exit_code, 0, "stderr-first exit code 0");
            ctx.expect_eq(r1->stdout_output.size(), kBytes, "stderr-first stdout exact 128 KiB");
            ctx.expect_eq(r1->stderr_output.size(), kBytes, "stderr-first stderr exact 128 KiB");
            ctx.expect(std::ranges::all_of(r1->stdout_output, [](char c) { return c == 'O'; }),
                       "stderr-first stdout bytes uncorrupted");
            ctx.expect(std::ranges::all_of(r1->stderr_output, [](char c) { return c == 'E'; }),
                       "stderr-first stderr bytes uncorrupted");
        }

        // Child fills stdout first (>64 KiB) then stderr (>64 KiB).
        argo::process::CommandSpec out_first;
#ifdef _WIN32
        out_first.args = {self_exe, "--helper-big-out-first"};
#else
        out_first.args = {
            "/bin/sh",
            "-c",
            "head -c 131072 /dev/zero | tr '\\0' 'O'; head -c 131072 /dev/zero | tr '\\0' 'E' >&2",
        };
#endif
        out_first.capture_stderr_separately = true;

        const auto r2 = native.run(out_first);
        ctx.expect(r2.has_value(), "128 KiB stdout-first dual-pipe completes without deadlock");
        if (r2) {
            ctx.expect_eq(r2->exit_code, 0, "stdout-first exit code 0");
            ctx.expect_eq(r2->stdout_output.size(), kBytes, "stdout-first stdout exact 128 KiB");
            ctx.expect_eq(r2->stderr_output.size(), kBytes, "stdout-first stderr exact 128 KiB");
            ctx.expect_eq(r2->output.size(), kBytes * 2, "combined output is 256 KiB");
        }
    }

    // 8. parse_cpu_list: valid singles/lists/ranges/dedup and malformed rejections
    {
        const auto single = argo::process::parse_cpu_list("0");
        ctx.expect(single.has_value() && *single == std::vector<int>{0},
                   "parse_cpu_list('0') -> {0}");

        const auto list = argo::process::parse_cpu_list("0,2");
        ctx.expect(list.has_value() && *list == std::vector<int>{0, 2},
                   "parse_cpu_list('0,2') -> {0, 2}");

        const auto range = argo::process::parse_cpu_list("0-3");
        ctx.expect(range.has_value() && *range == std::vector<int>{0, 1, 2, 3},
                   "parse_cpu_list('0-3') -> {0, 1, 2, 3}");

        const auto dedup = argo::process::parse_cpu_list("3,1-2,0,2");
        ctx.expect(dedup.has_value() && *dedup == std::vector<int>{0, 1, 2, 3},
                   "parse_cpu_list deduplicates and sorts overlapping entries");

        const auto single_range = argo::process::parse_cpu_list("4-4");
        ctx.expect(single_range.has_value() && *single_range == std::vector<int>{4},
                   "parse_cpu_list('4-4') -> {4}");

        const std::array<std::string_view, 9> invalid_specs = {
            "", "abc", "3-1", "-1", "0-", "0,,2", "0,", ",0", "0-1-2",
        };
        for (const std::string_view bad : invalid_specs) {
            const auto res = argo::process::parse_cpu_list(bad);
            ctx.expect(!res.has_value(),
                       std::format("parse_cpu_list rejects malformed '{}'", bad));
        }
    }

    // 9. NativeProcessRunner: CPU affinity pinning via CommandSpec::cpu_affinity
    {
        argo::process::NativeProcessRunner native;

#ifdef _WIN32
        DWORD_PTR parent_before = 0;
        DWORD_PTR sys_mask = 0;
        ::GetProcessAffinityMask(::GetCurrentProcess(), &parent_before, &sys_mask);

        argo::process::CommandSpec pinned;
        pinned.args = {self_exe, "--helper-affinity"};
        pinned.capture_output = true;
        pinned.cpu_affinity = "0";

        const auto res = native.run(pinned);
        ctx.expect(res.has_value(), "NativeProcessRunner with cpu_affinity='0' succeeds on Windows");
        if (res) {
            ctx.expect_eq(res->exit_code, 0, "pinned child exits 0");
            ctx.expect_eq(res->output, std::string("1"),
                          "child process starts pinned exclusively to CPU 0 (mask 0x1)");
        }

        DWORD_PTR parent_after = 0;
        ::GetProcessAffinityMask(::GetCurrentProcess(), &parent_after, &sys_mask);
        ctx.expect_eq(static_cast<std::uint64_t>(parent_after),
                      static_cast<std::uint64_t>(parent_before),
                      "parent process affinity mask is unchanged after pinned spawn");

        // Invalid cpu_affinity fails cleanly without launching child
        argo::process::CommandSpec bad_pin;
        bad_pin.args = {self_exe, "--helper-affinity"};
        bad_pin.cpu_affinity = "3-1";
        ctx.expect(!native.run(bad_pin).has_value(),
                   "NativeProcessRunner rejects invalid cpu_affinity '3-1'");
#elif defined(__linux__)
        auto read_self_cpus_allowed = []() -> std::string {
            std::ifstream in("/proc/self/status");
            std::string line;
            while (std::getline(in, line)) {
                if (line.starts_with("Cpus_allowed_list:")) {
                    return line;
                }
            }
            return {};
        };

        const std::string parent_before = read_self_cpus_allowed();

        argo::process::CommandSpec pinned;
        pinned.args = {"/bin/sh", "-c", "grep '^Cpus_allowed_list:' /proc/self/status"};
        pinned.capture_output = true;
        pinned.cpu_affinity = "0";

        const auto res = native.run(pinned);
        ctx.expect(res.has_value(), "NativeProcessRunner with cpu_affinity='0' succeeds on Linux");
        if (res) {
            ctx.expect_eq(res->exit_code, 0, "pinned child exits 0");
            const std::size_t colon = res->output.find(':');
            std::string_view mask_val = (colon == std::string::npos)
                                            ? std::string_view{}
                                            : std::string_view(res->output).substr(colon + 1);
            while (!mask_val.empty() &&
                   (mask_val.front() == ' ' || mask_val.front() == '\t')) {
                mask_val.remove_prefix(1);
            }
            while (!mask_val.empty() &&
                   (mask_val.back() == '\n' || mask_val.back() == '\r' ||
                    mask_val.back() == ' ')) {
                mask_val.remove_suffix(1);
            }
            ctx.expect_eq(std::string(mask_val), std::string("0"),
                          "child process starts pinned exclusively to CPU 0");
        }

        const std::string parent_after = read_self_cpus_allowed();
        ctx.expect_eq(parent_after, parent_before,
                      "calling thread CPU affinity is restored after pinned spawn");

        // Invalid cpu_affinity fails cleanly without launching child
        argo::process::CommandSpec bad_pin;
        bad_pin.args = {"true"};
        bad_pin.cpu_affinity = "3-1";
        ctx.expect(!native.run(bad_pin).has_value(),
                   "NativeProcessRunner rejects invalid cpu_affinity '3-1'");
#else
        argo::process::CommandSpec unsupported;
        unsupported.args = {"true"};
        unsupported.cpu_affinity = "0";
        const auto res = native.run(unsupported);
        ctx.expect(!res.has_value(),
                   "NativeProcessRunner returns clear error for cpu_affinity on non-Linux/Windows");
#endif
    }

    return ctx.summary();
}
