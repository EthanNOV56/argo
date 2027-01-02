import std;
import argo.test;
import argo.process;
import argo.process.posix;

int main() {
    argo::test::Context ctx;

    // 1. shell_quote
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

    // 2. join_shell_command
    {
        const std::vector<std::string> empty;
        ctx.expect_eq(argo::process::join_shell_command(empty), std::string(""),
                      "empty args joins to empty string");

        const std::vector<std::string> args = {"clang++-21", "-o", "my app", "src/main.cpp"};
        ctx.expect_eq(argo::process::join_shell_command(args),
                      std::string("clang++-21 -o 'my app' src/main.cpp"),
                      "joins args with quoting only where needed");
    }

    // 3. StdSystemRunner basic execution
    {
        argo::process::StdSystemRunner runner;

        const auto empty_res = runner.run(argo::process::CommandSpec{{}, std::nullopt});
        ctx.expect(!empty_res.has_value(), "empty command is rejected");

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
    }

    // 4. PosixProcessRunner: direct spawn, stdout+stderr capture, no shell injection
    {
        argo::process::PosixProcessRunner posix;

        const auto echoed = posix.run(argo::process::CommandSpec{
            {"echo", "hello $HOME; world"}, std::nullopt, /*capture_output=*/true});
        ctx.expect(echoed.has_value(), "posix echo succeeds");
        if (echoed) {
            ctx.expect_eq(echoed->exit_code, 0, "posix echo exit code 0");
            ctx.expect_eq(echoed->output, std::string("hello $HOME; world\n"),
                          "posix echo captures literal output without shell expansion");
        }

        const auto missing = posix.run(argo::process::CommandSpec{
            {"__nonexistent_argo_binary_xyz__"}, std::nullopt, /*capture_output=*/true});
        ctx.expect(!missing.has_value(), "posix_spawnp fails cleanly on nonexistent binary");
    }

    // 5. PosixProcessRunner: thread-safe isolated env_overrides (never mutates parent environ)
    {
        argo::process::PosixProcessRunner posix;

        argo::process::CommandSpec spec;
        spec.args = {"/bin/sh", "-c", R"(printf '%s|%s' "$ARGO_TEST_ENV_A" "$ARGO_TEST_ENV_B")"};
        spec.capture_output = true;
        spec.env_overrides = {
            {"ARGO_TEST_ENV_A", "alpha_value"},
            {"ARGO_TEST_ENV_B", "k=v with spaces"},
        };

        const auto res = posix.run(spec);
        ctx.expect(res.has_value(), "env_overrides command succeeds");
        if (res) {
            ctx.expect_eq(res->exit_code, 0, "env_overrides exit code 0");
            ctx.expect_eq(res->output, std::string("alpha_value|k=v with spaces"),
                          "child receives exact isolated env_overrides");
        }
        ctx.expect(std::getenv("ARGO_TEST_ENV_A") == nullptr,
                   "parent process environ is not mutated by env_overrides");

        // Concurrent threads with distinct env_overrides must stay isolated.
        constexpr std::size_t kThreads = 4;
        std::array<std::string, kThreads> thread_outputs;
        {
            std::vector<std::jthread> workers;
            workers.reserve(kThreads);
            for (std::size_t idx = 0; idx < kThreads; ++idx) {
                workers.emplace_back([&posix, &thread_outputs, idx]() {
                    argo::process::CommandSpec tspec;
                    tspec.args = {"/bin/sh", "-c", R"(printf '%s' "$ARGO_CONCURRENT_ID")"};
                    tspec.capture_output = true;
                    tspec.env_overrides = {{"ARGO_CONCURRENT_ID", std::format("worker-{}", idx)}};
                    if (const auto r = posix.run(tspec); r && r->exit_code == 0) {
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

    // 6. PosixProcessRunner: capture_stderr_separately splits stdout and stderr
    {
        argo::process::PosixProcessRunner posix;

        argo::process::CommandSpec spec;
        spec.args = {"/bin/sh", "-c", R"(printf 'out-1\nout-2\n'; printf 'err-1\nerr-2\n' >&2)"};
        spec.capture_stderr_separately = true;

        const auto res = posix.run(spec);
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

    // 7. PosixProcessRunner: >64 KiB dual-pipe non-deadlock test (both orderings)
    {
        argo::process::PosixProcessRunner posix;
        constexpr std::size_t kBytes = 131'072; // 128 KiB > 64 KiB Linux default pipe capacity

        // Child fills stderr first (>64 KiB) then stdout (>64 KiB): would deadlock any
        // implementation that drains stdout sequentially before stderr.
        argo::process::CommandSpec err_first;
        err_first.args = {
            "/bin/sh",
            "-c",
            "head -c 131072 /dev/zero | tr '\\0' 'E' >&2; head -c 131072 /dev/zero | tr '\\0' 'O'",
        };
        err_first.capture_stderr_separately = true;

        const auto r1 = posix.run(err_first);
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
        out_first.args = {
            "/bin/sh",
            "-c",
            "head -c 131072 /dev/zero | tr '\\0' 'O'; head -c 131072 /dev/zero | tr '\\0' 'E' >&2",
        };
        out_first.capture_stderr_separately = true;

        const auto r2 = posix.run(out_first);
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

    // 9. PosixProcessRunner: CPU affinity pinning via CommandSpec::cpu_affinity
    {
        argo::process::PosixProcessRunner posix;

#ifdef __linux__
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

        const auto res = posix.run(pinned);
        ctx.expect(res.has_value(), "PosixProcessRunner with cpu_affinity='0' succeeds on Linux");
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
        ctx.expect(!posix.run(bad_pin).has_value(),
                   "PosixProcessRunner rejects invalid cpu_affinity '3-1'");
#else
        argo::process::CommandSpec unsupported;
        unsupported.args = {"true"};
        unsupported.cpu_affinity = "0";
        const auto res = posix.run(unsupported);
        ctx.expect(!res.has_value(),
                   "PosixProcessRunner returns clear error for cpu_affinity on non-Linux");
#endif
    }

    return ctx.summary();
}
