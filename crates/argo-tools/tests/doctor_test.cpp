import std;
import argo.test;
import argo.fs;
import argo.json;
import argo.process;
import argo.process.native;
import argo.build.doctor;
import argo.toolchain.gcc;
import argo.toolchain.vs_env;

namespace {

class MockDoctorRunner final : public argo::process::ProcessRunner {
  public:
    std::map<std::string, std::string, std::less<>> tools;

    [[nodiscard]] std::expected<argo::process::ProcessResult, std::string>
    run(const argo::process::CommandSpec& spec) override {
        if (spec.args.empty()) {
            return std::unexpected("empty command");
        }
        if (const auto it = tools.find(spec.args[0]); it != tools.end()) {
            return argo::process::ProcessResult{0, it->second};
        }
#ifdef _WIN32
        const std::filesystem::path exe_path(spec.args[0]);
        const std::string fname = exe_path.filename().string();
        if (!fname.empty() && fname != spec.args[0]) {
            if (const auto it = tools.find(fname); it != tools.end()) {
                return argo::process::ProcessResult{0, it->second};
            }
        }
#endif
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

    // 2. Pure GCC / std.cc version parsing (both '/' and '\' separators) & evaluation
    {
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
                   "parses std.cc major version 15 with forward slashes");
        ctx.expect(argo::build::parse_std_cc_major_version(
                       "/usr/local/include/c++/16/bits/std.cc") == 16,
                   "parses std.cc major version 16 with forward slashes");
        ctx.expect(argo::build::parse_std_cc_major_version(
                       R"(C:\msys64\mingw64\include\c++\15\bits\std.cc)") == 15,
                   "parses std.cc major version 15 with Windows backslashes");
        ctx.expect(argo::build::parse_std_cc_major_version(
                       R"(C:\msys64\include\c++\16.2\bits\std.cc)") == 16,
                   "parses std.cc dotted major version 16 with Windows backslashes");
        ctx.expect(argo::build::parse_std_cc_major_version(
                       R"(C:/msys64/include/c++\14/bits/std.cc)") == 14,
                   "parses std.cc major version 14 with mixed separators");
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
    }

    // 2b. Issue #20: `std/` cache size soft threshold (256 MiB) hint evaluation
    {
        constexpr std::uintmax_t k256MiB = std::uintmax_t{256} * 1024ULL * 1024ULL;
        ctx.expect_eq(argo::build::kStdCacheSoftThresholdBytes, k256MiB,
                      "kStdCacheSoftThresholdBytes is 256 MiB");

        const auto below = argo::build::evaluate_cache_check(
            std::filesystem::path("/tmp/cache"), /*root_exists=*/true, /*total_files=*/4,
            /*total_bytes=*/k256MiB - 1, /*std_cache_bytes=*/k256MiB - 1);
        ctx.expect(below.status == argo::build::DoctorStatus::Ok && below.hint.empty(),
                   "std/ cache strictly below 256 MiB emits no cleanup hint");

        const auto at_threshold = argo::build::evaluate_cache_check(
            std::filesystem::path("/tmp/cache"), /*root_exists=*/true, /*total_files=*/8,
            /*total_bytes=*/k256MiB + 1024, /*std_cache_bytes=*/k256MiB);
        ctx.expect(at_threshold.status == argo::build::DoctorStatus::Ok &&
                       at_threshold.hint.find("argo clean --std-cache") != std::string::npos &&
                       at_threshold.hint.find("argo clean --cache") != std::string::npos,
                   "std/ cache at 256 MiB surfaces actionable argo clean --std-cache hint");

        const auto above = argo::build::evaluate_cache_check(
            std::filesystem::path("/tmp/cache"), /*root_exists=*/true, /*total_files=*/20,
            /*total_bytes=*/2ULL * k256MiB, /*std_cache_bytes=*/2ULL * k256MiB);
        ctx.expect(above.hint.find("512.00 MiB") != std::string::npos &&
                       above.hint.find("argo clean --std-cache") != std::string::npos,
                   "std/ cache at 512 MiB mentions formatted size and cleanup command");
    }

    // 2c. Issue #14: Optional `msvc-asan` doctor check (present -> Ok, absent -> Warn, never Missing)
    {
        auto tmp = argo::test::TempDir::create("doctor-msvc-asan");
        ctx.expect(tmp.has_value(), "created temp dir for msvc-asan doctor test");
        if (tmp) {
            const auto lib_x64 = tmp->path() / "lib" / "x64";
            ctx.expect(argo::fs::create_directories(lib_x64).has_value(), "mkdir lib/x64");
            const std::array<std::filesystem::path, 1> dirs{lib_x64};

            // Absent -> Warn (never Missing) with actionable VS / clang-cl message
            const auto absent_rt = argo::toolchain::find_msvc_asan_runtime_in_dirs(dirs, "amd64");
            ctx.expect(!absent_rt.has_value(), "absent MSVC ASan runtime returns nullopt");
            const auto warn_chk = argo::build::evaluate_msvc_asan_check(absent_rt);
            ctx.expect_eq(warn_chk.name, std::string("msvc-asan"), "check name == msvc-asan");
            ctx.expect(warn_chk.status == argo::build::DoctorStatus::Warn,
                       "absent msvc-asan reports Warn (not Missing)");
            ctx.expect_eq(
                warn_chk.detail,
                std::string("not installed (install Visual Studio 'C++ AddressSanitizer' "
                            "component or use 'argo irim --toolchain clang-cl')"),
                "absent msvc-asan detail gives actionable install and clang-cl instructions");

            // Present -> Ok with discovered runtime path
            const auto thunk = lib_x64 / "clang_rt.asan_dynamic_runtime_thunk-x86_64.lib";
            ctx.expect(argo::fs::write_text_file(thunk, "stub").has_value(),
                       "wrote stub MSVC ASan runtime thunk");
            const auto present_rt = argo::toolchain::find_msvc_asan_runtime_in_dirs(dirs, "amd64");
            ctx.expect(present_rt.has_value(), "present MSVC ASan runtime discovered");
            const auto ok_chk = argo::build::evaluate_msvc_asan_check(present_rt);
            ctx.expect_eq(ok_chk.name, std::string("msvc-asan"), "present check name == msvc-asan");
            ctx.expect(ok_chk.status == argo::build::DoctorStatus::Ok,
                       "present msvc-asan reports Ok");
            ctx.expect_eq(ok_chk.detail, thunk.lexically_normal().string(),
                          "present msvc-asan detail shows discovered library path");
            ctx.expect(ok_chk.hint.empty(), "present msvc-asan emits empty hint");
        }
    }

#ifdef _WIN32
    // 3. Windows mocked healthy environment + real cache breakdown directory
    {
        auto tmp = argo::test::TempDir::create("doctor-cache-win");
        ctx.expect(tmp.has_value(), "created temp cache dir");
        if (tmp) {
            ctx.expect(argo::fs::create_directories(tmp->path() / "std" / "fp1").has_value(),
                       "created std cache dir");
            ctx.expect(argo::fs::create_directories(tmp->path() / "git" / "repo1").has_value(),
                       "created git cache dir");
            ctx.expect(argo::fs::create_directories(tmp->path() / "cas" / "blobs").has_value(),
                       "created cas cache dir");
            ctx.expect(argo::fs::create_directories(tmp->path() / "vs_env").has_value(),
                       "created vs_env cache dir");
            ctx.expect(argo::fs::write_text_file(tmp->path() / "std" / "fp1" / "std.ifc",
                                                 std::string(100, 'A'))
                           .has_value(),
                       "wrote std.ifc");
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
            ctx.expect(argo::fs::write_text_file(tmp->path() / "vs_env" / "snap.json",
                                                 std::string(80, 'E'))
                           .has_value(),
                       "wrote vs_env snap");

            MockDoctorRunner runner;
            runner.tools = {
                {"cl.exe", "Microsoft (R) C/C++ Optimizing Compiler Version 19.50.35722 for x64\n"},
                {"link.exe", "Microsoft (R) Incremental Linker Version 14.50.35722.0\n"},
                {"lib.exe", "Microsoft (R) Library Manager Version 14.50.35722.0\n"},
                {"clang++.exe", "clang version 20.1.8\nTarget: x86_64-pc-windows-msvc\n"},
                {"clang-cl.exe", "clang version 20.1.8\nTarget: x86_64-pc-windows-msvc\n"},
                {"lld-link.exe", "LLD 20.1.8\n"},
                {"llvm-lib.exe", "OVERVIEW: LLVM Lib\n"},
                {"clang-scan-deps.exe", "LLVM (http://llvm.org/):\n  LLVM version 20.1.8\n"},
                {"clangd.exe", "clangd version 20.1.8\n"},
                {"clang-format.exe", "clang-format version 20.1.8\n"},
                {"clang-tidy.exe", "LLVM (http://llvm.org/):\n  LLVM version 20.1.8\n"},
                {"llvm-profdata.exe", "LLVM (http://llvm.org/):\n  LLVM version 20.1.8\n"},
                {"git.exe", "git version 2.52.0.windows.1\n"},
                {"tar.exe", "bsdtar 3.8.9 - libarchive 3.8.9\n"},
                {"curl.exe", "curl 8.23.0 (Windows)\n"},
                {"pkg-config.exe", "2.1.0\n"},
                {"xrepo.exe", "xrepo v2.9.6\n"},
                {"sccache.exe", "sccache 0.9.1\n"},
            };

            const auto report = argo::build::run_doctor(runner, tmp->path());

            // Must NOT mark missing POSIX `ar` or `gzip` as Missing on Windows!
            ctx.expect(find_check(report, "ar") == nullptr,
                       "Windows doctor does not require POSIX ar");
            ctx.expect(find_check(report, "gzip") == nullptr,
                       "Windows doctor does not require POSIX gzip");

            const auto* cl_chk = find_check(report, "cl.exe");
            ctx.expect(cl_chk != nullptr && cl_chk->status == argo::build::DoctorStatus::Ok,
                       "cl.exe detected as Ok");
            const auto* msvc_asan_chk = find_check(report, "msvc-asan");
            ctx.expect(msvc_asan_chk != nullptr &&
                           (msvc_asan_chk->status == argo::build::DoctorStatus::Ok ||
                            msvc_asan_chk->status == argo::build::DoctorStatus::Warn),
                       "msvc-asan check present and Ok or Warn (never Missing) when cl.exe found");
            const auto* link_chk = find_check(report, "link.exe");
            ctx.expect(link_chk != nullptr && link_chk->status == argo::build::DoctorStatus::Ok,
                       "link.exe detected as Ok");
            const auto* lib_chk = find_check(report, "lib.exe");
            ctx.expect(lib_chk != nullptr && lib_chk->status == argo::build::DoctorStatus::Ok,
                       "lib.exe detected as Ok");
            const auto* clang_chk = find_check(report, "clang++");
            ctx.expect(clang_chk != nullptr && clang_chk->status == argo::build::DoctorStatus::Ok,
                       "clang++ detected as Ok");
            const auto* clang_cl_chk = find_check(report, "clang-cl");
            ctx.expect(clang_cl_chk != nullptr &&
                           clang_cl_chk->status == argo::build::DoctorStatus::Ok,
                       "clang-cl detected as Ok");
            const auto* lld_chk = find_check(report, "lld-link");
            ctx.expect(lld_chk != nullptr && lld_chk->status == argo::build::DoctorStatus::Ok,
                       "lld-link detected as Ok");
            const auto* llvm_lib_chk = find_check(report, "llvm-lib");
            ctx.expect(llvm_lib_chk != nullptr &&
                           llvm_lib_chk->status == argo::build::DoctorStatus::Ok,
                       "llvm-lib detected as Ok");
            const auto* clangd_chk = find_check(report, "clangd");
            ctx.expect(clangd_chk != nullptr &&
                           clangd_chk->status == argo::build::DoctorStatus::Ok,
                       "clangd detected as Ok");
            const auto* tar_chk = find_check(report, "tar");
            ctx.expect(tar_chk != nullptr && tar_chk->status == argo::build::DoctorStatus::Ok &&
                           tar_chk->detail.find("bsdtar") != std::string::npos,
                       "tar detected as Ok (bsdtar)");
            const auto* cap_chk = find_check(report, "capabilities");
            ctx.expect(cap_chk != nullptr && cap_chk->status == argo::build::DoctorStatus::Ok,
                       "Windows capability notes present as Ok");
            if (cap_chk != nullptr) {
                ctx.expect(cap_chk->detail.find("TSan/LSan") != std::string::npos,
                           "capabilities detail notes TSan/LSan unavailability");
                ctx.expect(cap_chk->hint.find("argo fuzz") != std::string::npos &&
                               cap_chk->hint.find("argo bloat") != std::string::npos,
                           "capabilities hint notes argo fuzz and argo bloat constraints");
            }

            // Verify cache breakdown counts & byte sizes (5 subdirs on Windows)
            ctx.expect_eq(report.cache_breakdown.size(), std::size_t{5},
                          "5 cache subdirs reported on Windows (std, git, registry, cas, vs_env)");
            if (report.cache_breakdown.size() == 5) {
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

                ctx.expect_eq(report.cache_breakdown[3].name, std::string("cas"), "cas entry");
                ctx.expect_eq(report.cache_breakdown[3].file_count, std::size_t{2}, "cas 2 files");
                ctx.expect_eq(report.cache_breakdown[3].total_bytes, std::uintmax_t{550},
                              "cas 550 bytes");

                ctx.expect_eq(report.cache_breakdown[4].name, std::string("vs_env"),
                              "vs_env entry");
                ctx.expect_eq(report.cache_breakdown[4].file_count, std::size_t{1},
                              "vs_env 1 file");
                ctx.expect_eq(report.cache_breakdown[4].total_bytes, std::uintmax_t{80},
                              "vs_env 80 bytes");
            }

            // Plain, ANSI, and JSON report formatting
            const std::string plain = argo::build::format_doctor_report(report, false);
            const std::string ansi = argo::build::format_doctor_report(report, true);
            ctx.expect(plain.find("\x1b[") == std::string::npos,
                       "plain report contains no ANSI escapes");
            ctx.expect(ansi.find("\x1b[") != std::string::npos,
                       "ANSI report contains ANSI escapes");
            ctx.expect(plain.find("Cache Breakdown") != std::string::npos,
                       "report includes Cache Breakdown section");

            const std::string json_text = argo::build::format_doctor_json(report);
            const auto parsed = argo::json::parse_json(json_text);
            ctx.expect(parsed.has_value(), "doctor JSON parses cleanly");
            if (parsed) {
                const auto* checks = parsed->find("checks");
                ctx.expect(checks != nullptr && checks->is_array() &&
                               checks->as_array()->size() == report.checks.size(),
                           "JSON checks array matches report");
                const auto* cb = parsed->find("cache_breakdown");
                ctx.expect(cb != nullptr && cb->is_array() && cb->as_array()->size() == 5,
                           "JSON cache_breakdown has 5 entries on Windows");
            }

            // Below default 256 MiB threshold: cache check has no cleanup hint
            const auto* small_cache_chk = find_check(report, "cache");
            ctx.expect(small_cache_chk != nullptr && small_cache_chk->hint.empty(),
                       "small std/ cache emits no cleanup hint");

            // At/above soft threshold: run_doctor surfaces `argo clean --std-cache` hint
            const auto big_report = argo::build::run_doctor(runner, tmp->path(), /*threshold=*/64);
            const auto* big_cache_chk = find_check(big_report, "cache");
            ctx.expect(big_cache_chk != nullptr &&
                           big_cache_chk->hint.find("argo clean --std-cache") != std::string::npos,
                       "run_doctor emits argo clean --std-cache hint when std/ >= threshold");
            const std::string big_plain = argo::build::format_doctor_report(big_report, false);
            const std::string big_json = argo::build::format_doctor_json(big_report);
            ctx.expect(big_plain.find("argo clean --std-cache") != std::string::npos &&
                           big_json.find("argo clean --std-cache") != std::string::npos,
                       "formatted doctor report and JSON surface std/ cache cleanup hint");
        }
    }

    // 4. Windows missing compilers triggers Missing status; optional tools trigger Warn
    {
        MockDoctorRunner empty_runner;
        const auto report =
            argo::build::run_doctor(empty_runner, std::filesystem::path(R"(C:\nonexistent_argo)"));
        ctx.expect(!report.is_healthy(false), "unhealthy when all compilers are missing");
        const auto* cl_chk = find_check(report, "cl.exe");
        ctx.expect(cl_chk != nullptr && cl_chk->status == argo::build::DoctorStatus::Missing,
                   "cl.exe is Missing when no compiler is found");
        const auto* clang_chk = find_check(report, "clang++");
        ctx.expect(clang_chk != nullptr && clang_chk->status == argo::build::DoctorStatus::Missing,
                   "clang++ is Missing when no compiler is found");
        ctx.expect(find_check(report, "msvc-asan") == nullptr,
                   "msvc-asan is omitted when MSVC is not detected");
        ctx.expect(find_check(report, "ar") == nullptr, "POSIX ar is not checked on Windows");
        ctx.expect(find_check(report, "gzip") == nullptr, "POSIX gzip is not checked on Windows");
    }

    // 5. Windows clangd major version mismatch triggers Warn with hint
    {
        MockDoctorRunner mismatch_runner;
        mismatch_runner.tools = {
            {"cl.exe", "Microsoft (R) C/C++ Optimizing Compiler Version 19.50.35722 for x64\n"},
            {"link.exe", "Microsoft (R) Incremental Linker Version 14.50.35722.0\n"},
            {"lib.exe", "Microsoft (R) Library Manager Version 14.50.35722.0\n"},
            {"clang++.exe", "clang version 20.1.8\nTarget: x86_64-pc-windows-msvc\n"},
            {"clangd.exe", "clangd version 18.1.3\n"},
        };
        const auto report = argo::build::run_doctor(
            mismatch_runner, std::filesystem::path(R"(C:\nonexistent_argo)"));
        const auto* clangd_chk = find_check(report, "clangd");
        ctx.expect(clangd_chk != nullptr && clangd_chk->status == argo::build::DoctorStatus::Warn,
                   "mismatched clangd major version is Warn on Windows");
        if (clangd_chk != nullptr) {
            ctx.expect(clangd_chk->hint.find("18") != std::string::npos &&
                           clangd_chk->hint.find("20") != std::string::npos,
                       "mismatched clangd hint mentions both 18 and 20");
        }
    }

    // 6. Default Windows cache root resolution (no override -> LOCALAPPDATA/argo/cache or USERPROFILE)
    {
        MockDoctorRunner empty_runner;
        const auto report = argo::build::run_doctor(empty_runner);
        ctx.expect(!report.cache_root.empty(), "default Windows cache root is non-empty");
        const std::string root_str = report.cache_root.string();
        ctx.expect(root_str.find("argo") != std::string::npos ||
                       std::getenv("ARGO_CACHE_DIR") != nullptr,
                   "default Windows cache root includes argo cache path");
    }

    // 7. Live Windows host probe smoke test via NativeProcessRunner
    {
        argo::process::NativeProcessRunner live_runner;
        auto tmp = argo::test::TempDir::create("doctor-live-win");
        ctx.expect(tmp.has_value(), "created temp dir for live doctor");
        if (tmp) {
            const auto report = argo::build::run_doctor(live_runner, tmp->path());
            ctx.expect(report.checks.size() >= 20, "live Windows doctor ran all expected checks");
            ctx.expect(report.is_healthy(false), "live Windows dev host is healthy");
            ctx.expect_eq(report.missing_count, std::size_t{0},
                          "live Windows host has zero missing required checks");
            const auto* cl_chk = find_check(report, "cl.exe");
            ctx.expect(cl_chk != nullptr && cl_chk->status == argo::build::DoctorStatus::Ok,
                       "live Windows host detected cl.exe");
            const auto* std_ixx_chk = find_check(report, "std.ixx");
            ctx.expect(std_ixx_chk != nullptr &&
                           std_ixx_chk->status == argo::build::DoctorStatus::Ok,
                       "live Windows host detected MSVC STL std.ixx");
            const auto* vs_env_chk = find_check(report, "vs-env");
            ctx.expect(vs_env_chk != nullptr && vs_env_chk->status == argo::build::DoctorStatus::Ok,
                       "live Windows host detected vs-env");
            const auto* msvc_asan_chk = find_check(report, "msvc-asan");
            ctx.expect(msvc_asan_chk != nullptr &&
                           (msvc_asan_chk->status == argo::build::DoctorStatus::Ok ||
                            msvc_asan_chk->status == argo::build::DoctorStatus::Warn),
                       "live Windows host reports msvc-asan as Ok or Warn (never Missing)");
            const auto* tar_chk = find_check(report, "tar");
            ctx.expect(tar_chk != nullptr && tar_chk->status == argo::build::DoctorStatus::Ok,
                       "live Windows host detected tar.exe");
            const auto* curl_chk = find_check(report, "curl");
            ctx.expect(curl_chk != nullptr && curl_chk->status == argo::build::DoctorStatus::Ok,
                       "live Windows host detected curl.exe");
            const std::string text = argo::build::format_doctor_report(report, false);
            ctx.expect(text.find("Argo Doctor Report") != std::string::npos,
                       "live Windows doctor formatted cleanly");
        }
    }
#else
    // 3. Mocked full healthy Unix environment + real cache breakdown directory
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

            // Below default 256 MiB threshold: cache check has no cleanup hint
            const auto* small_cache_chk = find_check(report, "cache");
            ctx.expect(small_cache_chk != nullptr && small_cache_chk->hint.empty(),
                       "small std/ cache emits no cleanup hint");

            // At/above soft threshold: run_doctor surfaces `argo clean --std-cache` hint
            const auto big_report = argo::build::run_doctor(runner, tmp->path(), /*threshold=*/64);
            const auto* big_cache_chk = find_check(big_report, "cache");
            ctx.expect(big_cache_chk != nullptr &&
                           big_cache_chk->hint.find("argo clean --std-cache") != std::string::npos,
                       "run_doctor emits argo clean --std-cache hint when std/ >= threshold");
            const std::string big_plain = argo::build::format_doctor_report(big_report, false);
            const std::string big_json = argo::build::format_doctor_json(big_report);
            ctx.expect(big_plain.find("argo clean --std-cache") != std::string::npos &&
                           big_json.find("argo clean --std-cache") != std::string::npos,
                       "formatted doctor report and JSON surface std/ cache cleanup hint");
        }
    }

    // 4. Missing compilers & ar triggers Missing status; optional tools trigger Warn with hints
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

    // 5. Fallback tool detection (`clang++`, `ld.lld`, `clang-format`)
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

    // 6. clangd major version mismatch against clang++ triggers Warn with upgrade hint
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

    // 7. End-to-end run_doctor check against mocked g++ whenever host has any std.cc
    {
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

        // When both g++-16 and g++-15 exist, run_doctor prefers g++-16.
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

    // 8. Live host probe smoke test via NativeProcessRunner
    {
        argo::process::NativeProcessRunner live_runner;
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
#endif

    return ctx.summary();
}
