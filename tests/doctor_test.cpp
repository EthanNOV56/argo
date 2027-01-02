import std;
import argo.test;
import argo.fs;
import argo.json;
import argo.process;
import argo.process.posix;
import argo.build.doctor;
import argo.toolchain.gcc;

namespace {

class MockDoctorRunner final : public argo::process::ProcessRunner {
  public:
    std::map<std::string, std::string, std::less<>> tools;

    [[nodiscard]] std::expected<argo::process::ProcessResult, std::string>
    run(const argo::process::CommandSpec& spec) override {
        if (spec.args.empty()) {
            return std::unexpected("empty command");
        }
        const auto it = tools.find(spec.args[0]);
        if (it != tools.end()) {
            return argo::process::ProcessResult{0, it->second};
        }
        return std::unexpected(std::format("not found: {}", spec.args[0]));
    }
};

const argo::build::DoctorCheck* find_check(const argo::build::DoctorReport& report,
                                           std::string_view name) {
    for (const auto& c : report.checks) {
        if (c.name == name) {
            return &c;
        }
    }
    return nullptr;
}

} // namespace

int main() {
    argo::test::Context ctx;

    // 1. format_byte_size checks
    {
        ctx.expect_eq(argo::build::format_byte_size(0), std::string("0 B"), "0 bytes");
        ctx.expect_eq(argo::build::format_byte_size(512), std::string("512 B"), "512 bytes");
        ctx.expect_eq(argo::build::format_byte_size(2048), std::string("2.0 KiB"), "2 KiB");
        ctx.expect_eq(argo::build::format_byte_size(3ULL * 1024ULL * 1024ULL),
                      std::string("3.00 MiB"), "3 MiB");
    }

    // 2. Mocked full healthy environment + real cache breakdown directory
    {
        auto tmp = argo::test::TempDir::create("doctor-cache");
        ctx.expect(tmp.has_value(), "created temp cache dir");
        if (tmp) {
            ctx.expect(argo::fs::create_directories(tmp->path() / "std" / "fp1").has_value(),
                       "created std cache dir");
            ctx.expect(argo::fs::create_directories(tmp->path() / "git" / "repo1").has_value(),
                       "created git cache dir");
            ctx.expect(argo::fs::create_directories(tmp->path() / "cas" / "blobs").has_value(),
                       "created cas cache dir");
            ctx.expect(argo::fs::write_text_file(tmp->path() / "std" / "fp1" / "std.pcm",
                                                 std::string(100, 'A'))
                           .has_value(),
                       "wrote std.pcm");
            ctx.expect(argo::fs::write_text_file(tmp->path() / "git" / "repo1" / "pack",
                                                 std::string(250, 'B'))
                           .has_value(),
                       "wrote git pack");
            ctx.expect(argo::fs::write_text_file(tmp->path() / "cas" / "blobs" / "b1",
                                                 std::string(400, 'C'))
                           .has_value(),
                       "wrote cas blob 1");
            ctx.expect(argo::fs::write_text_file(tmp->path() / "cas" / "blobs" / "b2",
                                                 std::string(150, 'D'))
                           .has_value(),
                       "wrote cas blob 2");

            MockDoctorRunner runner;
            runner.tools = {
                {"clang++-21", "Ubuntu clang version 21.1.0\nTarget: x86_64-pc-linux-gnu\n"},
                {"g++-15", "g++-15 (Ubuntu 15.1.0) 15.1.0\n"},
                {"mold", "mold 2.37.0\n"},
                {"ar", "GNU ar (GNU Binutils) 2.43\n"},
                {"clangd-21", "Ubuntu clangd version 21.1.0\n"},
                {"clang-format-21", "clang-format version 21.1.0\n"},
                {"clang-tidy-21", "LLVM version 21.1.0\n"},
                {"clang-scan-deps-21", "clang-scan-deps version 21.1.0\n"},
                {"llvm-profdata-21", "LLVM version 21.1.0\n"},
                {"pkg-config", "1.8.1\n"},
                {"git", "git version 2.47.0\n"},
                {"tar", "tar (GNU tar) 1.35\n"},
                {"gzip", "gzip 1.13\n"},
                {"curl", "curl 8.9.1\n"},
                {"sccache", "sccache 0.9.1\n"},
            };

            const auto report = argo::build::run_doctor(runner, tmp->path());
            ctx.expect_eq(report.missing_count, std::size_t{0}, "no missing required tools");
            ctx.expect(report.is_healthy(false), "report is healthy");

            const auto* clang_chk = find_check(report, "clang++");
            ctx.expect(clang_chk != nullptr && clang_chk->status == argo::build::DoctorStatus::Ok,
                       "clang++ detected as Ok");
            const auto* clangd_chk = find_check(report, "clangd");
            ctx.expect(clangd_chk != nullptr &&
                           clangd_chk->status == argo::build::DoctorStatus::Ok,
                       "clangd detected as Ok");
            const auto* sccache_chk = find_check(report, "sccache");
            ctx.expect(sccache_chk != nullptr &&
                           sccache_chk->status == argo::build::DoctorStatus::Ok,
                       "sccache detected as Ok");

            // Verify cache breakdown counts & byte sizes
            ctx.expect_eq(report.cache_breakdown.size(), std::size_t{4},
                          "4 cache subdirs reported (std, git, registry, cas)");
            if (report.cache_breakdown.size() == 4) {
                ctx.expect_eq(report.cache_breakdown[0].name, std::string("std"), "std entry");
                ctx.expect_eq(report.cache_breakdown[0].file_count, std::size_t{1}, "std 1 file");
                ctx.expect_eq(report.cache_breakdown[0].total_bytes, std::uintmax_t{100},
                              "std 100 bytes");

                ctx.expect_eq(report.cache_breakdown[1].name, std::string("git"), "git entry");
                ctx.expect_eq(report.cache_breakdown[1].file_count, std::size_t{1}, "git 1 file");
                ctx.expect_eq(report.cache_breakdown[1].total_bytes, std::uintmax_t{250},
                              "git 250 bytes");

                ctx.expect_eq(report.cache_breakdown[2].name, std::string("registry"),
                              "registry entry");
                ctx.expect(!report.cache_breakdown[2].exists, "registry dir absent");
                ctx.expect_eq(report.cache_breakdown[2].file_count, std::size_t{0},
                              "registry 0 files");

                ctx.expect_eq(report.cache_breakdown[3].name, std::string("cas"), "cas entry");
                ctx.expect_eq(report.cache_breakdown[3].file_count, std::size_t{2}, "cas 2 files");
                ctx.expect_eq(report.cache_breakdown[3].total_bytes, std::uintmax_t{550},
                              "cas 550 bytes");
            }

            // Plain & ANSI report formatting
            const std::string plain = argo::build::format_doctor_report(report, false);
            const std::string ansi = argo::build::format_doctor_report(report, true);
            ctx.expect(plain.find("\x1b[") == std::string::npos,
                       "plain report contains no ANSI escapes");
            ctx.expect(ansi.find("\x1b[") != std::string::npos,
                       "ANSI report contains ANSI escapes");
            ctx.expect(plain.find("Cache Breakdown") != std::string::npos,
                       "report includes Cache Breakdown section");

            // JSON output parses cleanly via argo.json
            const std::string json_text = argo::build::format_doctor_json(report);
            const auto parsed = argo::json::parse_json(json_text);
            ctx.expect(parsed.has_value(), "doctor JSON parses cleanly");
            if (parsed) {
                const auto* checks = parsed->find("checks");
                ctx.expect(checks != nullptr && checks->is_array() &&
                               checks->as_array()->size() == report.checks.size(),
                           "JSON checks array matches report");
                const auto* cb = parsed->find("cache_breakdown");
                ctx.expect(cb != nullptr && cb->is_array() && cb->as_array()->size() == 4,
                           "JSON cache_breakdown has 4 entries");
            }
        }
    }

    // 3. Missing compilers & ar triggers Missing status; optional tools trigger Warn with hints
    {
        MockDoctorRunner empty_runner;
        const auto report =
            argo::build::run_doctor(empty_runner, std::filesystem::path("/nonexistent_argo_cache"));
        ctx.expect(!report.is_healthy(false), "unhealthy when all compilers and ar are missing");
        ctx.expect(report.missing_count >= 3, "clang++, g++, and ar reported as Missing");
        ctx.expect(report.warn_count >= 10, "optional tools reported as Warn");

        const auto* ar_chk = find_check(report, "ar");
        ctx.expect(ar_chk != nullptr && ar_chk->status == argo::build::DoctorStatus::Missing,
                   "ar is Missing");
        ctx.expect(ar_chk != nullptr && !ar_chk->hint.empty(), "ar includes install hint");

        const auto* linker_chk = find_check(report, "fast-linker");
        ctx.expect(linker_chk != nullptr && linker_chk->status == argo::build::DoctorStatus::Warn,
                   "missing mold/lld is Warn");
    }

    // 4. Fallback tool detection (`clang++`, `ld.lld`, `clang-format`)
    {
        MockDoctorRunner fallback_runner;
        fallback_runner.tools = {
            {"clang++", "clang version 21.0.0\n"},
            {"ld.lld", "LLD 21.0.0\n"},
            {"ar", "GNU ar 2.43\n"},
            {"clang-format", "clang-format version 21.0.0\n"},
        };
        const auto report =
            argo::build::run_doctor(fallback_runner, std::filesystem::path("/nonexistent_cache"));
        const auto* clang_chk = find_check(report, "clang++");
        ctx.expect(clang_chk != nullptr && clang_chk->status == argo::build::DoctorStatus::Ok &&
                       clang_chk->detail.find("clang++") != std::string::npos,
                   "falls back to clang++");
        const auto* ld_chk = find_check(report, "fast-linker");
        ctx.expect(ld_chk != nullptr && ld_chk->status == argo::build::DoctorStatus::Ok &&
                       ld_chk->detail.find("ld.lld") != std::string::npos,
                   "falls back to ld.lld");
        const auto* gcc_chk = find_check(report, "g++");
        ctx.expect(gcc_chk != nullptr && gcc_chk->status == argo::build::DoctorStatus::Warn,
                   "missing g++ is Warn when clang++ is available");
        ctx.expect(!report.is_healthy(true), "strict mode fails when warnings are present");
    }

    // 5. clangd major version mismatch against clang++ triggers Warn with upgrade hint
    {
        MockDoctorRunner mismatch_runner;
        mismatch_runner.tools = {
            {"clang++-21", "Ubuntu clang version 21.1.0\nTarget: x86_64-pc-linux-gnu\n"},
            {"clangd", "Ubuntu clangd version 18.1.3\n"},
            {"ar", "GNU ar 2.43\n"},
        };
        const auto report =
            argo::build::run_doctor(mismatch_runner, std::filesystem::path("/nonexistent_cache"));
        const auto* clangd_chk = find_check(report, "clangd");
        ctx.expect(clangd_chk != nullptr && clangd_chk->status == argo::build::DoctorStatus::Warn,
                   "mismatched clangd major version is Warn");
        if (clangd_chk != nullptr) {
            ctx.expect(clangd_chk->detail.find("clangd") != std::string::npos &&
                           clangd_chk->detail.find("18.1.3") != std::string::npos,
                       "mismatched clangd detail includes binary and version");
            ctx.expect(clangd_chk->hint.find("18") != std::string::npos &&
                           clangd_chk->hint.find("21") != std::string::npos,
                       "mismatched clangd hint mentions both 18 and 21");
        }
    }

    // 6. g++ vs std.cc major-version parsing & mismatch warning checks
    {
        // Pure version parsers
        ctx.expect(argo::build::parse_gcc_major_version(
                       "g++-16 (Ubuntu 16-20260101-0ubuntu1) 16.0.1 20260101 (experimental)") == 16,
                   "parses GCC 16 from Ubuntu experimental version line");
        ctx.expect(argo::build::parse_gcc_major_version("g++-15 (Ubuntu 15.2.0-4ubuntu1) 15.2.0") ==
                       15,
                   "parses GCC 15 from Ubuntu version line");
        ctx.expect(argo::build::parse_gcc_major_version("g++ (GCC) 15.2.1 20250808") == 15,
                   "parses GCC 15 from generic GCC version line");
        ctx.expect(!argo::build::parse_gcc_major_version("not-a-compiler").has_value(),
                   "returns nullopt for unparseable GCC version line");

        ctx.expect(argo::build::parse_std_cc_major_version("/usr/include/c++/15/bits/std.cc") == 15,
                   "parses std.cc major version 15");
        ctx.expect(argo::build::parse_std_cc_major_version(
                       "/usr/local/include/c++/16/bits/std.cc") == 16,
                   "parses std.cc major version 16");
        ctx.expect(!argo::build::parse_std_cc_major_version("/custom/path/std.cc").has_value(),
                   "returns nullopt for non-versioned std.cc path");

        // Pure std.cc check evaluation: mismatch -> Warn, match -> Ok
        const auto mismatch = argo::build::evaluate_std_cc_check(
            std::filesystem::path("/usr/include/c++/15/bits/std.cc"), 16, /*has_gcc=*/true,
            /*has_std_cppm=*/true);
        ctx.expect(mismatch.status == argo::build::DoctorStatus::Warn,
                   "g++ v16 with std.cc v15 reports DoctorStatus::Warn");
        ctx.expect_eq(mismatch.detail,
                      std::string("/usr/include/c++/15/bits/std.cc (version mismatch: g++ is v16, "
                                  "std.cc is v15)"),
                      "mismatch detail states g++ and std.cc major versions");
        ctx.expect_eq(mismatch.hint,
                      std::string("install libstdc++-16-dev so --toolchain gcc matches g++-16"),
                      "mismatch hint gives actionable install command");

        const auto matched = argo::build::evaluate_std_cc_check(
            std::filesystem::path("/usr/include/c++/15/bits/std.cc"), 15, /*has_gcc=*/true,
            /*has_std_cppm=*/true);
        ctx.expect(matched.status == argo::build::DoctorStatus::Ok,
                   "g++ v15 with std.cc v15 reports DoctorStatus::Ok");
        ctx.expect_eq(matched.detail, std::string("/usr/include/c++/15/bits/std.cc"),
                      "matched std.cc detail is clean path");
        ctx.expect(matched.hint.empty(), "matched std.cc emits empty hint");

        const auto missing_16 = argo::build::evaluate_std_cc_check(
            std::nullopt, 16, /*has_gcc=*/true, /*has_std_cppm=*/false);
        ctx.expect(missing_16.status == argo::build::DoctorStatus::Missing,
                   "missing std.cc with g++ only reports Missing");
        ctx.expect(missing_16.hint.find("libstdc++-16-dev") != std::string::npos,
                   "missing std.cc hint matches detected g++ major version");

        // End-to-end run_doctor check against mocked g++ whenever host has any std.cc
        constexpr std::array<std::string_view, 5> kHostStdCc = {
            "/usr/include/c++/16/bits/std.cc",
            "/usr/local/include/c++/16/bits/std.cc",
            "/usr/include/c++/15/bits/std.cc",
            "/usr/local/include/c++/15/bits/std.cc",
            "/usr/include/c++/14/bits/std.cc",
        };
        std::optional<int> host_std_ver;
        for (const std::string_view p : kHostStdCc) {
            if (const auto ex = argo::fs::exists(std::filesystem::path(p)); ex && *ex) {
                host_std_ver = argo::build::parse_std_cc_major_version(p);
                break;
            }
        }
        if (host_std_ver) {
            // Mock a g++ with a guaranteed-different major version (99) -> Warn
            MockDoctorRunner gcc_mismatch_runner;
            gcc_mismatch_runner.tools = {
                {"clang++-21", "Ubuntu clang version 21.1.0\n"},
                {"g++-16", "g++-16 (Ubuntu 99.0.1) 99.0.1\n"},
                {"ar", "GNU ar 2.43\n"},
            };
            const auto bad_rep = argo::build::run_doctor(
                gcc_mismatch_runner, std::filesystem::path("/nonexistent_cache"));
            const auto* bad_std = find_check(bad_rep, "std.cc");
            ctx.expect(bad_std != nullptr && bad_std->status == argo::build::DoctorStatus::Warn,
                       "run_doctor emits Warn when mocked g++ version != host std.cc version");
            if (bad_std != nullptr) {
                ctx.expect(bad_std->detail.find("version mismatch: g++ is v99") !=
                               std::string::npos,
                           "run_doctor std.cc detail reports version mismatch");
                ctx.expect(bad_std->hint.find("libstdc++-99-dev") != std::string::npos,
                           "run_doctor std.cc hint suggests matching libstdc++-dev");
            }

            // Mock a g++ matching the detected host std.cc major version -> Ok
            MockDoctorRunner gcc_match_runner;
            gcc_match_runner.tools = {
                {"clang++-21", "Ubuntu clang version 21.1.0\n"},
                {"g++", std::format("g++ (Ubuntu {}.1.0) {}.1.0\n", *host_std_ver, *host_std_ver)},
                {"ar", "GNU ar 2.43\n"},
            };
            const auto ok_rep = argo::build::run_doctor(
                gcc_match_runner, std::filesystem::path("/nonexistent_cache"));
            const auto* ok_std = find_check(ok_rep, "std.cc");
            ctx.expect(ok_std != nullptr && ok_std->status == argo::build::DoctorStatus::Ok,
                       "run_doctor emits Ok when mocked g++ version matches host std.cc version");
        }

        // Bug #3: When both g++-16 and g++-15 exist, run_doctor prefers g++-16 (aligned with
        // discover_gcc_config).
        {
            MockDoctorRunner dual_gcc_runner;
            dual_gcc_runner.tools = {
                {"clang++-21", "Ubuntu clang version 21.1.0\n"},
                {"g++-16", "g++-16 (Ubuntu 16.0.1) 16.0.1\n"},
                {"g++-15", "g++-15 (Ubuntu 15.2.0) 15.2.0\n"},
                {"ar", "GNU ar 2.43\n"},
            };
            const auto dual_rep = argo::build::run_doctor(
                dual_gcc_runner, std::filesystem::path("/nonexistent_cache"));
            const auto* gcc_chk = find_check(dual_rep, "g++");
            ctx.expect(gcc_chk != nullptr && gcc_chk->status == argo::build::DoctorStatus::Ok &&
                           gcc_chk->detail.starts_with("g++-16"),
                       "run_doctor prefers g++-16 over g++-15 when both are available");
        }
    }

    // 7. Live host probe smoke test via PosixProcessRunner
    {
        argo::process::PosixProcessRunner live_runner;
        auto tmp = argo::test::TempDir::create("doctor-live");
        ctx.expect(tmp.has_value(), "created temp dir for live doctor");
        if (tmp) {
            const auto report = argo::build::run_doctor(live_runner, tmp->path());
            ctx.expect(report.checks.size() >= 17, "live doctor ran all expected checks");
            ctx.expect(report.ok_count >= 2, "live host detected at least compiler + ar");
            const auto* ar_chk = find_check(report, "ar");
            ctx.expect(ar_chk != nullptr && ar_chk->status == argo::build::DoctorStatus::Ok,
                       "live host has ar installed");
            const std::string text = argo::build::format_doctor_report(report, false);
            ctx.expect(text.find("Argo Doctor Report") != std::string::npos,
                       "live doctor formatted cleanly");

            // Bug #3 live parity check: when host has a paired GCC + matching std.cc,
            // `argo doctor` and `discover_gcc_config()` agree on the exact compiler binary!
            const auto* gcc_chk = find_check(report, "g++");
            const auto* std_cc_chk = find_check(report, "std.cc");
            const auto gcc_cfg = argo::toolchain::discover_gcc_config();
            if (gcc_cfg && gcc_chk != nullptr && gcc_chk->status == argo::build::DoctorStatus::Ok &&
                std_cc_chk != nullptr && std_cc_chk->status == argo::build::DoctorStatus::Ok) {
                ctx.expect(gcc_chk->detail.starts_with(gcc_cfg->compiler + " ") ||
                               gcc_chk->detail == gcc_cfg->compiler,
                           "live argo doctor and discover_gcc_config agree on g++ compiler version");
            }
        }
    }

    return ctx.summary();
}
