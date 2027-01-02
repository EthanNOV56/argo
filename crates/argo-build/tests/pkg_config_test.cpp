import std;
import argo.test;
import argo.process;
import argo.process.native;
import argo.build.pkg_config;

namespace {

class MockPkgConfigRunner final : public argo::process::ProcessRunner {
  public:
    bool fail_spawn = false;
    int exit_code = 0;
    std::string stdout_text;
    std::string stderr_text;
    std::vector<argo::process::CommandSpec> recorded;

    [[nodiscard]] std::expected<argo::process::ProcessResult, std::string>
    run(const argo::process::CommandSpec& spec) override {
        recorded.push_back(spec);
        if (fail_spawn) {
            return std::unexpected("No such file or directory");
        }
        return argo::process::ProcessResult{exit_code, stdout_text + stderr_text, stdout_text,
                                            stderr_text};
    }
};

} // namespace

int main() {
    argo::test::Context ctx;

    // 1. parse_pkg_config_tokens: standard, separated, quoted, escaped, and dedup
    {
        const auto parsed = argo::build::parse_pkg_config_tokens(
            R"(-I/usr/include/zlib -I /opt/inc -I/usr/include/zlib -I"/opt/my lib/include" )"
            R"(-I'/opt/single dir/inc' -I/opt/esc\ dir/inc -DFOO=1 -D BAR -pthread )"
            R"(-Wl,-rpath,/opt/lib -L/opt/lib -L /usr/local/lib -lz -l ssl -lm)");
        ctx.expect(parsed.has_value(), "parses rich pkg-config token stream");
        if (parsed) {
            ctx.expect_eq(parsed->include_dirs.size(), std::size_t{5},
                          "deduplicates -I and parses quoted/escaped paths");
            if (parsed->include_dirs.size() == 5) {
                ctx.expect_eq(parsed->include_dirs[0], std::string("/usr/include/zlib"), "inc[0]");
                ctx.expect_eq(parsed->include_dirs[1], std::string("/opt/inc"), "inc[1]");
                ctx.expect_eq(parsed->include_dirs[2], std::string("/opt/my lib/include"),
                              "inc[2] double-quoted path with space");
                ctx.expect_eq(parsed->include_dirs[3], std::string("/opt/single dir/inc"),
                              "inc[3] single-quoted path with space");
                ctx.expect_eq(parsed->include_dirs[4], std::string("/opt/esc dir/inc"),
                              "inc[4] backslash-escaped space");
            }
            ctx.expect_eq(parsed->defines.size(), std::size_t{2}, "parses 2 defines");
            if (parsed->defines.size() == 2) {
                ctx.expect_eq(parsed->defines[0], std::string("FOO=1"), "def[0]");
                ctx.expect_eq(parsed->defines[1], std::string("BAR"), "def[1]");
            }
            ctx.expect_eq(parsed->flags.size(), std::size_t{2}, "keeps misc & -Wl flags");
            if (parsed->flags.size() == 2) {
                ctx.expect_eq(parsed->flags[0], std::string("-pthread"), "flag[0]");
                ctx.expect_eq(parsed->flags[1], std::string("-Wl,-rpath,/opt/lib"), "flag[1]");
            }
            ctx.expect_eq(parsed->link_dirs.size(), std::size_t{2}, "parses 2 link dirs");
            ctx.expect_eq(parsed->links.size(), std::size_t{3}, "parses 3 link libs");
            if (parsed->links.size() == 3) {
                ctx.expect_eq(parsed->links[0], std::string("z"), "link[0]");
                ctx.expect_eq(parsed->links[1], std::string("ssl"), "link[1]");
                ctx.expect_eq(parsed->links[2], std::string("m"), "link[2]");
            }
        }

        // Windows backslash paths (unquoted & quoted) preserved without stripping `\`
        const auto win_parsed = argo::build::parse_pkg_config_tokens(
            R"(-IC:\vcpkg\installed\x64-windows\include -I"C:\Program Files\My Lib\include" )"
            R"(-LC:\vcpkg\installed\x64-windows\lib -lzlib)");
        ctx.expect(win_parsed.has_value(), "parses Windows backslash pkg-config paths");
        if (win_parsed) {
            ctx.expect_eq(win_parsed->include_dirs.size(), std::size_t{2}, "2 Windows include dirs");
            if (win_parsed->include_dirs.size() == 2) {
                ctx.expect_eq(win_parsed->include_dirs[0],
                              std::string(R"(C:\vcpkg\installed\x64-windows\include)"),
                              "unquoted Windows include path preserves backslashes");
                ctx.expect_eq(win_parsed->include_dirs[1],
                              std::string(R"(C:\Program Files\My Lib\include)"),
                              "quoted Windows include path preserves backslashes");
            }
            ctx.expect_eq(win_parsed->link_dirs.size(), std::size_t{1}, "1 Windows link dir");
            if (!win_parsed->link_dirs.empty()) {
                ctx.expect_eq(win_parsed->link_dirs[0],
                              std::string(R"(C:\vcpkg\installed\x64-windows\lib)"),
                              "unquoted Windows link dir preserves backslashes");
            }
            ctx.expect(win_parsed->links == std::vector<std::string>{"zlib"}, "Windows -lzlib");
        }
    }

    // 2. Malformed token inputs rejected cleanly
    {
        ctx.expect(!argo::build::parse_pkg_config_tokens("-I'unterminated").has_value(),
                   "rejects unterminated single quote");
        ctx.expect(!argo::build::parse_pkg_config_tokens(R"(-I"unterminated)").has_value(),
                   "rejects unterminated double quote");
        ctx.expect(!argo::build::parse_pkg_config_tokens("-lz -I").has_value(),
                   "rejects dangling -I without argument");
    }

    // 3. resolve_pkg_config (mocked)
    {
        MockPkgConfigRunner runner;
        const std::vector<std::string> empty;
        const auto noop = argo::build::resolve_pkg_config(empty, runner);
        ctx.expect(noop.has_value() && noop->links.empty(), "empty package list is a no-op");
        ctx.expect(runner.recorded.empty(), "empty package list does not spawn pkg-config");

        runner.stdout_text = "-I/usr/include/demo -DDEMO=1 -L/usr/lib/demo -ldemo\n";
        runner.stderr_text = "warning: ignored stderr chatter\n";
        const std::vector<std::string> pkgs = {"demo"};
        const auto ok = argo::build::resolve_pkg_config(pkgs, runner);
        ctx.expect(ok.has_value(), "mocked resolve_pkg_config succeeds");
        if (ok) {
            ctx.expect_eq(ok->include_dirs.size(), std::size_t{1}, "captured 1 include dir");
            ctx.expect_eq(ok->links.size(), std::size_t{1}, "captured 1 link lib");
            if (!ok->links.empty()) {
                ctx.expect_eq(ok->links[0], std::string("demo"), "link lib is demo");
            }
        }
        ctx.expect_eq(runner.recorded.size(), std::size_t{1}, "invoked pkg-config once");
        if (!runner.recorded.empty()) {
            ctx.expect(runner.recorded[0].capture_stderr_separately,
                       "uses capture_stderr_separately");
            ctx.expect_eq(runner.recorded[0].args.size(), std::size_t{4}, "4 argv entries");
            ctx.expect_eq(runner.recorded[0].args[0], std::string("pkg-config"), "argv[0]");
            ctx.expect_eq(runner.recorded[0].args[1], std::string("--cflags"), "argv[1]");
            ctx.expect_eq(runner.recorded[0].args[2], std::string("--libs"), "argv[2]");
            ctx.expect_eq(runner.recorded[0].args[3], std::string("demo"), "argv[3]");
        }

        // Non-zero exit surfaces stderr
        MockPkgConfigRunner missing_pkg;
        missing_pkg.exit_code = 1;
        missing_pkg.stderr_text =
            "Package nonexistent-xyz was not found in the pkg-config search path.\n";
        const auto err = argo::build::resolve_pkg_config(pkgs, missing_pkg);
        ctx.expect(!err.has_value(), "non-zero exit fails");
        if (!err) {
            ctx.expect(err.error().find("nonexistent-xyz") != std::string::npos,
                       "error includes pkg-config stderr message");
        }

        // Missing pkg-config binary
        MockPkgConfigRunner no_bin;
        no_bin.fail_spawn = true;
        const auto spawn_err = argo::build::resolve_pkg_config(pkgs, no_bin);
        ctx.expect(!spawn_err.has_value(), "missing pkg-config returns error");

        // Option-injection and control-char package names rejected without spawning pkg-config
        MockPkgConfigRunner inj_runner;
        for (const std::string& bad :
             std::array<std::string, 4>{"", "-bad", "--upload-pack=evil", "zlib\n--evil"}) {
            const std::vector<std::string> bad_pkgs = {bad};
            const auto inj_res = argo::build::resolve_pkg_config(bad_pkgs, inj_runner);
            ctx.expect(!inj_res.has_value(), "rejected unsafe pkg-config package name");
        }
        ctx.expect(inj_runner.recorded.empty(),
                   "invalid pkg-config package names rejected before spawning");

        // Extra search paths inject PKG_CONFIG_PATH (for vcpkg/Conan .pc integration)
        MockPkgConfigRunner path_runner;
        path_runner.stdout_text = "-I/vcpkg/inc -L/vcpkg/lib -lcustom\n";
        const std::vector<std::string> extra_paths = {"/vcpkg/lib/pkgconfig",
                                                      "/conan/lib/pkgconfig"};
        const auto with_paths = argo::build::resolve_pkg_config(pkgs, path_runner, extra_paths);
        ctx.expect(with_paths.has_value(), "resolve_pkg_config with extra_search_paths succeeds");
        if (!path_runner.recorded.empty()) {
            const auto it = path_runner.recorded[0].env_overrides.find("PKG_CONFIG_PATH");
            ctx.expect(it != path_runner.recorded[0].env_overrides.end(),
                       "PKG_CONFIG_PATH injected into env_overrides");
            if (it != path_runner.recorded[0].env_overrides.end()) {
#ifdef _WIN32
                ctx.expect(it->second.starts_with("/vcpkg/lib/pkgconfig;/conan/lib/pkgconfig"),
                           "extra_search_paths prepended to PKG_CONFIG_PATH with ';' on Windows");
#else
                ctx.expect(it->second.starts_with("/vcpkg/lib/pkgconfig:/conan/lib/pkgconfig"),
                           "extra_search_paths prepended to PKG_CONFIG_PATH in order");
#endif
            }
        }
    }

    // 4. Optional live host smoke check against `pkg-config zlib` if installed
    {
        argo::process::NativeProcessRunner posix;
        argo::process::CommandSpec check;
        check.args = {"pkg-config", "--exists", "zlib"};
        check.capture_output = true;
        const auto probe = posix.run(check);
        if (probe && probe->exit_code == 0) {
            const std::vector<std::string> zlib = {"zlib"};
            const auto flags = argo::build::resolve_pkg_config(zlib, posix);
            ctx.expect(flags.has_value(), "live pkg-config zlib succeeds");
            if (flags) {
                const bool has_z = std::ranges::find(flags->links, "z") != flags->links.end();
                ctx.expect(has_z, "live pkg-config zlib includes -lz");
            }
        }
    }

    return ctx.summary();
}
