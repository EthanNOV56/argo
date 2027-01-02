import std;
import argo.test;
import argo.process;
import argo.build.xrepo;

namespace {

class SequenceXrepoRunner final : public argo::process::ProcessRunner {
  public:
    struct Response {
        bool fail_spawn = false;
        int exit_code = 0;
        std::string stdout_text = {};
        std::string stderr_text = {};
    };

    std::vector<Response> responses;
    std::vector<argo::process::CommandSpec> recorded;

    [[nodiscard]] std::expected<argo::process::ProcessResult, std::string>
    run(const argo::process::CommandSpec& spec) override {
        recorded.push_back(spec);
        const std::size_t idx = recorded.size() - 1;
        Response resp;
        if (idx < responses.size()) {
            resp = responses[idx];
        } else if (!responses.empty()) {
            resp = responses.back();
        }
        if (resp.fail_spawn) {
            return std::unexpected("No such file or directory");
        }
        return argo::process::ProcessResult{resp.exit_code, resp.stdout_text + resp.stderr_text,
                                            resp.stdout_text, resp.stderr_text};
    }
};

} // namespace

int main() {
    argo::test::Context ctx;

    // 1. effective_xrepo_configs: Clang+libc++ vs GCC+libstdc++ vs Windows MSVC ABI vs override
    {
        argo::build::XrepoOptions clang_opts;
        clang_opts.toolchain = "clang";
        clang_opts.stdlib = "libc++";
#ifdef _WIN32
        ctx.expect_eq(argo::build::effective_xrepo_configs(clang_opts), std::string(""),
                      "Windows does not hardcode Unix libc++ flags in xrepo configs");
#else
        ctx.expect_eq(argo::build::effective_xrepo_configs(clang_opts),
                      std::string("runtimes='c++_shared',cxxflags='-stdlib=libc++'"),
                      "clang+libc++ emits libc++ ABI-aligned xrepo configs");
#endif

        argo::build::XrepoOptions gcc_opts;
        gcc_opts.toolchain = "gcc";
        gcc_opts.stdlib = "libstdc++";
        ctx.expect_eq(argo::build::effective_xrepo_configs(gcc_opts), std::string(""),
                      "gcc+libstdc++ uses default xrepo configs");

        argo::build::XrepoOptions msvc_opts;
        msvc_opts.toolchain = "msvc";
        msvc_opts.stdlib = "msvc-stl";
        ctx.expect_eq(argo::build::effective_xrepo_configs(msvc_opts), std::string(""),
                      "msvc does not emit Unix libc++ configs");

        argo::build::XrepoOptions clang_cl_opts;
        clang_cl_opts.toolchain = "clang-cl";
        clang_cl_opts.stdlib = "msvc-stl";
        ctx.expect_eq(argo::build::effective_xrepo_configs(clang_cl_opts), std::string(""),
                      "clang-cl does not emit Unix libc++ configs");

        argo::build::XrepoOptions custom_opts = clang_opts;
        custom_opts.configs_override = "runtimes='c++_static',shared=false";
        ctx.expect_eq(argo::build::effective_xrepo_configs(custom_opts),
                      std::string("runtimes='c++_static',shared=false"),
                      "explicit configs_override wins");
    }

    // 2. parse_xrepo_flags: -I/-isystem/-D/-L/-l/-Wl/-pthread/direct libs + std filtering
    {
        const auto parsed = argo::build::parse_xrepo_flags(
            R"(-I/opt/xrepo/fmt/include -isystem /opt/xrepo/sys/inc -DFMT_SHARED=1 )"
            R"(-std=c++17 -stdlib=libstdc++ -pthread -Wl,-rpath,/opt/xrepo/fmt/lib )"
            R"(-L/opt/xrepo/fmt/lib -lfmt /opt/xrepo/custom/lib/libfoo.so /opt/xrepo/bar/libbar.a)");
        ctx.expect(parsed.has_value(), "parse_xrepo_flags succeeds on full flag stream");
        if (parsed) {
            ctx.expect_eq(parsed->include_dirs.size(), std::size_t{2}, "parsed -I and -isystem");
            if (parsed->include_dirs.size() == 2) {
                ctx.expect_eq(parsed->include_dirs[0], std::string("/opt/xrepo/fmt/include"),
                              "inc[0]");
                ctx.expect_eq(parsed->include_dirs[1], std::string("/opt/xrepo/sys/inc"), "inc[1]");
            }
            ctx.expect_eq(parsed->defines.size(), std::size_t{1}, "parsed 1 define");
            ctx.expect_eq(parsed->flags.size(), std::size_t{1},
                          "filtered -std=c++17/-stdlib=libstdc++ and kept -pthread");
            if (!parsed->flags.empty()) {
                ctx.expect_eq(parsed->flags[0], std::string("-pthread"), "kept -pthread");
            }
            ctx.expect_eq(parsed->link_dirs.size(), std::size_t{2},
                          "captured -L and direct .so parent dir");
            ctx.expect_eq(parsed->links.size(), std::size_t{3},
                          "captured -lfmt, libfoo.so, libbar.a");
            ctx.expect_eq(parsed->link_flags.size(), std::size_t{2},
                          "captured -Wl,-rpath and -pthread in link_flags");
        }

        ctx.expect(!argo::build::parse_xrepo_flags("-I'unterminated").has_value(),
                   "rejects unterminated quote");
        ctx.expect(!argo::build::parse_xrepo_flags("-l").has_value(),
                   "rejects dangling -l without argument");

        // MSVC flags, Windows backslashes, /LIBPATH:, *.lib, *.dll, and /link
        const auto msvc_parsed = argo::build::parse_xrepo_flags(
            R"(/IC:\xrepo\fmt\include /I C:\xrepo\sys\inc /DFMT_SHARED=1 /D WIN32_LEAN_AND_MEAN )"
            R"(/std:c++17 /link /LIBPATH:C:\xrepo\fmt\lib fmt.lib C:\xrepo\extra\bin\extra.dll )"
            R"(/OPT:REF)");
        ctx.expect(msvc_parsed.has_value(), "parse_xrepo_flags succeeds on MSVC flag stream");
        if (msvc_parsed) {
            ctx.expect_eq(msvc_parsed->include_dirs.size(), std::size_t{2},
                          "parsed /I<dir> and /I <dir> preserving Windows backslashes");
            if (msvc_parsed->include_dirs.size() == 2) {
                ctx.expect_eq(msvc_parsed->include_dirs[0], std::string(R"(C:\xrepo\fmt\include)"),
                              "MSVC inc[0]");
                ctx.expect_eq(msvc_parsed->include_dirs[1], std::string(R"(C:\xrepo\sys\inc)"),
                              "MSVC inc[1]");
            }
            ctx.expect_eq(msvc_parsed->defines.size(), std::size_t{2}, "parsed /D<def> and /D <def>");
            ctx.expect(msvc_parsed->flags.empty(),
                       "filtered /std:c++17 and consumed /link without leaking to compile flags");
            ctx.expect_eq(msvc_parsed->link_dirs.size(), std::size_t{2},
                          "captured /LIBPATH: and direct .dll parent dir");
            if (msvc_parsed->link_dirs.size() == 2) {
                ctx.expect_eq(msvc_parsed->link_dirs[0], std::string(R"(C:\xrepo\fmt\lib)"),
                              "MSVC link_dir[0]");
                ctx.expect_eq(msvc_parsed->link_dirs[1], std::string(R"(C:\xrepo\extra\bin)"),
                              "MSVC link_dir[1] from .dll parent");
            }
            ctx.expect(msvc_parsed->links ==
                           std::vector<std::string>{"fmt.lib", R"(C:\xrepo\extra\bin\extra.dll)"},
                       "captured fmt.lib and direct .dll path");
            ctx.expect(msvc_parsed->link_flags == std::vector<std::string>{"/OPT:REF"},
                       "trailing flags after /link routed to link_flags");
        }
        ctx.expect(!argo::build::parse_xrepo_flags("/I").has_value(),
                   "rejects dangling /I without argument");
        ctx.expect(!argo::build::parse_xrepo_flags("/D").has_value(),
                   "rejects dangling /D without argument");
    }

    // 3. resolve_xrepo_packages: no-op on empty, direct fetch hit
    {
        SequenceXrepoRunner runner;
        argo::build::XrepoOptions opts;
        const std::vector<std::string> empty;
        const auto noop = argo::build::resolve_xrepo_packages(empty, opts, runner);
        ctx.expect(noop.has_value() && noop->links.empty(), "empty xrepo list is no-op");
        ctx.expect(runner.recorded.empty(), "empty xrepo list spawns 0 processes");

        runner.responses = {
            {false, 0, "-I/x/inc -L/x/lib -lz\n", ""},
        };
        const std::vector<std::string> pkgs = {"zlib"};
        const auto hit = argo::build::resolve_xrepo_packages(pkgs, opts, runner);
        ctx.expect(hit.has_value(), "xrepo fetch hit succeeds");
        ctx.expect_eq(runner.recorded.size(), std::size_t{1}, "only 1 fetch call on cache hit");
        if (!runner.recorded.empty()) {
            const auto& args = runner.recorded[0].args;
            ctx.expect(std::ranges::find(args, "fetch") != args.end(), "invoked xrepo fetch");
            ctx.expect(std::ranges::find(args, "--toolchain=clang") != args.end(),
                       "passed --toolchain=clang");
#ifdef _WIN32
            const bool has_libcxx_cfg = std::ranges::any_of(args, [](const std::string& a) {
                return a.find("-stdlib=libc++") != std::string::npos;
            });
            ctx.expect(!has_libcxx_cfg, "Windows xrepo fetch does not pass -stdlib=libc++");
#else
            ctx.expect(std::ranges::find(
                           args, "--configs=runtimes='c++_shared',cxxflags='-stdlib=libc++'") !=
                           args.end(),
                       "passed libc++ ABI configs");
#endif
        }
    }

    // 4. resolve_xrepo_packages: fetch miss -> auto install -> fetch retry
    {
        SequenceXrepoRunner runner;
        runner.responses = {
            {false, 1, "", "package(fmt) not found\n"},
            {false, 0, "installed fmt\n", ""},
            {false, 0, "-I/x/fmt/include -L/x/fmt/lib -lfmt\n", ""},
        };
        argo::build::XrepoOptions opts;
        opts.mode = "release";
        opts.auto_install = true;
        opts.offline = false;

        const std::vector<std::string> pkgs = {"fmt 11.x"};
        const auto res = argo::build::resolve_xrepo_packages(pkgs, opts, runner);
        ctx.expect(res.has_value(), "auto-install + retry fetch succeeds");
        ctx.expect_eq(runner.recorded.size(), std::size_t{3},
                      "ran fetch -> install -y -> fetch (3 invocations)");
        if (runner.recorded.size() == 3) {
            ctx.expect_eq(runner.recorded[1].args[1], std::string("install"),
                          "second invocation is xrepo install");
            ctx.expect(std::ranges::find(runner.recorded[1].args, "-y") !=
                           runner.recorded[1].args.end(),
                       "install passes -y non-interactive flag");
        }
        if (res) {
            ctx.expect_eq(res->links.size(), std::size_t{1}, "fetched fmt link");
        }
    }

    // 5. Offline mode refuses auto-install; missing binary returns clear error
    {
        SequenceXrepoRunner offline_runner;
        offline_runner.responses = {
            {false, 1, "", "not installed\n"},
        };
        argo::build::XrepoOptions opts;
        opts.offline = true;
        const std::vector<std::string> pkgs = {"zlib"};
        const auto err = argo::build::resolve_xrepo_packages(pkgs, opts, offline_runner);
        ctx.expect(!err.has_value(), "offline fetch miss fails without installing");
        ctx.expect_eq(offline_runner.recorded.size(), std::size_t{1},
                      "offline mode only attempts fetch once");

        SequenceXrepoRunner missing_bin;
        missing_bin.responses = {{true, 1, "", ""}};
        const auto spawn_err = argo::build::resolve_xrepo_packages(pkgs, opts, missing_bin);
        ctx.expect(!spawn_err.has_value() &&
                       spawn_err.error().find("install xmake/xrepo") != std::string::npos,
                   "missing xrepo binary returns actionable error");
    }

    // 6. Option-injection and control-char package names rejected without spawning xrepo
    {
        SequenceXrepoRunner runner;
        argo::build::XrepoOptions opts;
        for (const std::string& bad :
             std::array<std::string, 4>{"", "-bad", "--upload-pack=evil", "zlib\n--evil"}) {
            const std::vector<std::string> pkgs = {bad};
            const auto res = argo::build::resolve_xrepo_packages(pkgs, opts, runner);
            ctx.expect(!res.has_value(), "rejected unsafe xrepo package name");
        }
        ctx.expect(runner.recorded.empty(),
                   "invalid xrepo package names rejected before spawning xrepo");
    }

    return ctx.summary();
}
