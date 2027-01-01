import std;
import argo.test;
import argo.fs;
import argo.json;
import argo.process;
import argo.process.posix;
import argo.build.doctor;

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

    // 6. Live host probe smoke test via PosixProcessRunner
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
        }
    }

    return ctx.summary();
}
