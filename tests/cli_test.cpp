import std;
import argo.test;
import argo.build.ide;
import argo.cli;
import argo.cmd.scaffold;
import argo.fs;
import argo.toolchain;
import argo.ui;

int main() {
    argo::test::Context ctx;
    using argo::cli::AddCommand;
    using argo::cli::BenchCommand;
    using argo::cli::BloatCommand;
    using argo::cli::BuildCommand;
    using argo::cli::CheckCommand;
    using argo::cli::CleanCommand;
    using argo::cli::ClippyCommand;
    using argo::cli::CompdbCommand;
    using argo::cli::CompletionsCommand;
    using argo::cli::DenyCommand;
    using argo::cli::DocCommand;
    using argo::cli::DoctorCommand;
    using argo::cli::FetchCommand;
    using argo::cli::FixCommand;
    using argo::cli::FmtCommand;
    using argo::cli::FuzzCommand;
    using argo::cli::HelpCommand;
    using argo::cli::IdeCommand;
    using argo::cli::MetadataCommand;
    using argo::cli::MigrateCommand;
    using argo::cli::find_external_subcommand;
    using argo::cli::resolve_external_subcommand;
    using argo::cli::InitCommand;
    using argo::cli::InstallCommand;
    using argo::cli::IrimCommand;
    using argo::cli::NewCommand;
    using argo::cli::parse_args;
    using argo::cli::parse_invocation;
    using argo::cli::PublishCommand;
    using argo::cli::RemoveCommand;
    using argo::cli::RunCommand;
    using argo::cli::SearchCommand;
    using argo::cli::TestCommand;
    using argo::cli::TreeCommand;
    using argo::cli::UninstallCommand;
    using argo::cli::UpdateCommand;
    using argo::cli::usage_text;
    using argo::cli::usage_text_for;
    using argo::cli::VersionCommand;
    using argo::cli::WatchCommand;
    using argo::cli::YankCommand;
    using argo::build::ide::IdeKind;
    using argo::cmd::ProjectKind;
    using argo::cmd::VcsKind;
    using argo::toolchain::BuildProfile;
    using argo::ui::ColorMode;
    using argo::ui::Verbosity;

    // 1. Help & Version invocations
    {
        const std::vector<std::string_view> empty;
        const auto res = parse_args(empty);
        ctx.expect(res.has_value() && std::holds_alternative<HelpCommand>(*res),
                   "empty args -> HelpCommand");
    }
    for (const std::string_view flag : {"help", "-h", "--help"}) {
        const std::array<std::string_view, 1> args{flag};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() && std::holds_alternative<HelpCommand>(*res) &&
                       !std::get<HelpCommand>(*res).subcommand.has_value(),
                   "help flag -> HelpCommand{nullopt}");
    }
    {
        const std::array<std::string_view, 2> args{"help", "build"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() && std::holds_alternative<HelpCommand>(*res) &&
                       std::get<HelpCommand>(*res).subcommand == std::optional<std::string>{"build"},
                   "help build -> HelpCommand{\"build\"}");
    }
    for (const std::string_view flag : {"--version", "-V", "version"}) {
        const std::array<std::string_view, 1> args{flag};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() && std::holds_alternative<VersionCommand>(*res),
                   "version flag -> VersionCommand");
    }

    // 2. Global options (before & after subcommand, --frozen implications, conflicts)
    {
        const std::array<std::string_view, 13> args{
            "-v",       "--color=always", "--frozen",   "--toolchain", "gcc",
            "--target", "aarch64-linux",  "--wrapper",  "sccache",     "build",
            "-p",       "core",           "--workspace"};
        const auto inv = parse_invocation(args);
        ctx.expect(inv.has_value(), "global options before & after subcommand succeed");
        if (inv) {
            ctx.expect(inv->global.verbosity == Verbosity::Verbose, "-v sets Verbose");
            ctx.expect(inv->global.color == ColorMode::Always, "--color=always");
            ctx.expect(inv->global.frozen && inv->global.locked && inv->global.offline,
                       "--frozen implies --locked and --offline");
            ctx.expect(inv->global.toolchain == std::optional<std::string>{"gcc"},
                       "--toolchain gcc");
            ctx.expect(inv->global.target == std::optional<std::string>{"aarch64-linux"},
                       "--target");
            ctx.expect(inv->global.wrapper == std::optional<std::string>{"sccache"}, "--wrapper");
            ctx.expect_eq(inv->global.packages.size(), std::size_t{1}, "-p core");
            ctx.expect(inv->global.workspace, "--workspace");
            ctx.expect(std::holds_alternative<BuildCommand>(inv->command), "command is build");
        }
    }
    {
        const std::array<std::string_view, 6> args{"build", "-q", "--color", "never", "-p", "a"};
        const auto inv = parse_invocation(args);
        ctx.expect(inv.has_value(), "global flags after subcommand succeed");
        if (inv) {
            ctx.expect(inv->global.verbosity == Verbosity::Quiet, "-q sets Quiet");
            ctx.expect(inv->global.color == ColorMode::Never, "--color never");
        }
    }
    {
        const std::array<std::string_view, 3> args{"-q", "-v", "build"};
        ctx.expect(!parse_invocation(args).has_value(), "rejects -q and -v together");
    }
    {
        const std::array<std::string_view, 3> args{"--toolchain", "msvc", "build"};
        const auto inv = parse_invocation(args);
        ctx.expect(inv.has_value() && inv->global.toolchain == std::optional<std::string>{"msvc"},
                   "accepts --toolchain msvc");
    }
    {
        const std::array<std::string_view, 3> args{"--toolchain", "clang-cl", "build"};
        const auto inv = parse_invocation(args);
        ctx.expect(inv.has_value() &&
                       inv->global.toolchain == std::optional<std::string>{"clang-cl"},
                   "accepts --toolchain clang-cl");
    }
    {
        const std::array<std::string_view, 3> args{"--toolchain", "unknown_tc", "build"};
        ctx.expect(!parse_invocation(args).has_value(), "rejects invalid --toolchain");
    }
    {
        const std::array<std::string_view, 2> args{"--color=neon", "build"};
        ctx.expect(!parse_invocation(args).has_value(), "rejects invalid --color");
    }

    // 3. `new` and `init`
    {
        const std::array<std::string_view, 2> args{"new", "demo"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "new demo succeeds");
        if (res) {
            const auto* cmd = std::get_if<NewCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->path == "demo" && cmd->kind == ProjectKind::Bin,
                       "new demo defaults to Bin");
        }
    }
    {
        const std::array<std::string_view, 3> args{"new", "--lib", "my-lib"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "new --lib my-lib succeeds");
        if (res) {
            const auto* cmd = std::get_if<NewCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->path == "my-lib" && cmd->kind == ProjectKind::Lib,
                       "new --lib kind is Lib");
        }
    }
    {
        const std::array<std::string_view, 1> args{"new"};
        ctx.expect(!parse_args(args).has_value(), "new without path fails");
    }
    {
        const std::array<std::string_view, 4> args{"new", "demo", "--bin", "--lib"};
        ctx.expect(!parse_args(args).has_value(), "new with both --bin and --lib fails");
    }
    {
        const std::array<std::string_view, 1> args{"init"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "init succeeds");
        if (res) {
            const auto* cmd = std::get_if<InitCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->path.empty() && cmd->kind == ProjectKind::Bin,
                       "init defaults to cwd Bin");
        }
    }
    {
        const std::array<std::string_view, 3> args{"init", "my_dir", "--lib"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "init my_dir --lib succeeds");
        if (res) {
            const auto* cmd = std::get_if<InitCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->path == "my_dir" && cmd->kind == ProjectKind::Lib,
                       "init my_dir --lib");
        }
    }
    {
        const std::array<std::string_view, 7> args{"new",   "demo", "--vcs",      "none",
                                                   "--ide", "zed",  "--no-compdb"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "new with --vcs --ide --no-compdb succeeds");
        if (res) {
            const auto* cmd = std::get_if<NewCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->path == "demo" && cmd->vcs == VcsKind::None &&
                           cmd->ide == IdeKind::Zed && cmd->no_compdb,
                       "new parses --vcs none --ide zed --no-compdb");
        }
    }
    {
        const std::array<std::string_view, 4> args{"init", "--vcs=git", "--ide=vscode",
                                                   "--no-compdb"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "init with --vcs=git --ide=vscode --no-compdb succeeds");
        if (res) {
            const auto* cmd = std::get_if<InitCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->vcs == VcsKind::Git &&
                           cmd->ide == IdeKind::VsCode && cmd->no_compdb,
                       "init parses --vcs=git --ide=vscode --no-compdb");
        }
    }
    {
        const std::array<std::string_view, 4> args{"new", "demo", "--vcs", "svn"};
        ctx.expect(!parse_args(args).has_value(), "new rejects invalid --vcs");
    }
    {
        const std::array<std::string_view, 4> args{"new", "demo", "--ide", "notepad"};
        ctx.expect(!parse_args(args).has_value(), "new rejects invalid --ide");
    }
    // `new` and `init` --edition support
    {
        const std::array<std::string_view, 2> args{"new", "demo"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() && std::get<NewCommand>(*res).edition == "23",
                   "new defaults to edition 23");
    }
    {
        const std::array<std::string_view, 1> args{"init"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() && std::get<InitCommand>(*res).edition == "23",
                   "init defaults to edition 23");
    }
    {
        const std::array<std::string_view, 4> args{"new", "foo", "--edition", "17"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "new foo --edition 17 succeeds");
        if (res) {
            const auto* cmd = std::get_if<NewCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->path == "foo" && cmd->kind == ProjectKind::Bin &&
                           cmd->edition == "17",
                       "new foo --edition 17 sets edition=17");
        }
    }
    {
        const std::array<std::string_view, 4> args{"new", "foo", "--edition=26", "--lib"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "new foo --edition=26 --lib succeeds");
        if (res) {
            const auto* cmd = std::get_if<NewCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->path == "foo" && cmd->kind == ProjectKind::Lib &&
                           cmd->edition == "26",
                       "new foo --edition=26 --lib sets kind=Lib, edition=26");
        }
    }
    {
        const std::array<std::string_view, 3> args{"init", "--edition", "20"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "init --edition 20 succeeds");
        if (res) {
            const auto* cmd = std::get_if<InitCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->path.empty() && cmd->kind == ProjectKind::Bin &&
                           cmd->edition == "20",
                       "init --edition 20 sets edition=20");
        }
    }
    for (const std::string_view ed : {"11", "14", "17", "20", "23", "26"}) {
        const std::array<std::string_view, 4> new_args{"new", "proj", "--edition", ed};
        const auto nres = parse_args(new_args);
        ctx.expect(nres.has_value() && std::get<NewCommand>(*nres).edition == ed,
                   std::format("new accepts --edition {}", ed));

        const std::array<std::string_view, 3> init_args{"init", "--edition", ed};
        const auto ires = parse_args(init_args);
        ctx.expect(ires.has_value() && std::get<InitCommand>(*ires).edition == ed,
                   std::format("init accepts --edition {}", ed));
    }
    for (const std::string_view bad_ed : {"98", "25", "03", "c++17", ""}) {
        const std::array<std::string_view, 4> new_args{"new", "foo", "--edition", bad_ed};
        ctx.expect(!parse_args(new_args).has_value(),
                   std::format("new rejects invalid --edition '{}'", bad_ed));

        const std::array<std::string_view, 3> init_args{"init", "--edition", bad_ed};
        ctx.expect(!parse_args(init_args).has_value(),
                   std::format("init rejects invalid --edition '{}'", bad_ed));
    }
    {
        const std::array<std::string_view, 3> args{"new", "foo", "--edition"};
        ctx.expect(!parse_args(args).has_value(), "new rejects --edition without value");
    }
    {
        const std::array<std::string_view, 3> args{"new", "foo", "--edition="};
        ctx.expect(!parse_args(args).has_value(), "new rejects empty --edition=");
    }
    {
        const auto new_help = usage_text_for("new");
        const auto init_help = usage_text_for("init");
        ctx.expect(new_help.has_value() && new_help->find("--edition") != std::string_view::npos,
                   "usage_text_for(\"new\") documents --edition");
        ctx.expect(init_help.has_value() && init_help->find("--edition") != std::string_view::npos,
                   "usage_text_for(\"init\") documents --edition");
    }
    {
        const std::array<std::string_view, 1> args{"ide"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "ide defaults to setup auto");
        if (res) {
            const auto* cmd = std::get_if<IdeCommand>(&*res);
            ctx.expect(cmd != nullptr && !cmd->detect_only && cmd->ide == IdeKind::Auto &&
                           !cmd->force && !cmd->no_compdb,
                       "ide default fields");
        }
    }
    {
        const std::array<std::string_view, 7> args{"ide",   "setup",      "--ide",    "zed",
                                                   "--force", "--no-compdb", "--release"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "ide setup with flags succeeds");
        if (res) {
            const auto* cmd = std::get_if<IdeCommand>(&*res);
            ctx.expect(cmd != nullptr && !cmd->detect_only && cmd->ide == IdeKind::Zed &&
                           cmd->force && cmd->no_compdb && cmd->profile == BuildProfile::Release,
                       "ide setup parses all flags");
        }
    }
    {
        const std::array<std::string_view, 2> args{"ide", "detect"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() && std::get<IdeCommand>(*res).detect_only,
                   "ide detect sets detect_only");
    }
    {
        const std::array<std::string_view, 2> args{"ide", "bogus"};
        ctx.expect(!parse_args(args).has_value(), "ide rejects unknown positional arg");
    }

    // 4. `build`, `run`, `check`, `clean`, `test`, `compdb`
    {
        const std::array<std::string_view, 15> args{
            "build",      "--release", "-j8",     "--bin",     "cli",
            "--bins",     "--example", "demo",    "--examples", "--test",
            "bar",        "--tests",   "--bench", "foo",       "--benches"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "build with all target flags succeeds");
        if (res) {
            const auto* cmd = std::get_if<BuildCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->profile == BuildProfile::Release &&
                           cmd->jobs == std::size_t{8} && cmd->bin == "cli" && cmd->bins &&
                           cmd->example_filter == "demo" && cmd->build_examples &&
                           cmd->test_filter == "bar" && cmd->build_tests &&
                           cmd->bench_filter == "foo" && cmd->build_benches,
                       "build parses all target flags");
        }
    }
    {
        const std::array<std::string_view, 2> args{"build", "--benches"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "build --benches succeeds");
        if (res) {
            const auto* cmd = std::get_if<BuildCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->profile == BuildProfile::Debug &&
                           cmd->build_benches && !cmd->bench_filter.has_value() &&
                           !cmd->build_tests && !cmd->all_targets,
                       "build --benches sets build_benches in Debug profile");
        }
    }
    {
        const std::array<std::string_view, 3> args{"build", "--release", "--benches"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "build --release --benches succeeds");
        if (res) {
            const auto* cmd = std::get_if<BuildCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->profile == BuildProfile::Release &&
                           cmd->build_benches && !cmd->bench_filter.has_value(),
                       "build --release --benches sets Release + build_benches");
        }
    }
    {
        const std::array<std::string_view, 3> args{"build", "--bench", "foo"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "build --bench foo succeeds");
        if (res) {
            const auto* cmd = std::get_if<BuildCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->bench_filter == std::optional<std::string>{"foo"} &&
                           !cmd->build_benches,
                       "build --bench foo sets bench_filter");
        }
    }
    {
        const std::array<std::string_view, 2> args{"build", "--bench=foo"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() &&
                       std::get<BuildCommand>(*res).bench_filter ==
                           std::optional<std::string>{"foo"},
                   "build --bench=foo sets bench_filter");
    }
    {
        const std::array<std::string_view, 2> args{"build", "--tests"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "build --tests succeeds");
        if (res) {
            const auto* cmd = std::get_if<BuildCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->build_tests && !cmd->test_filter.has_value() &&
                           !cmd->build_benches,
                       "build --tests sets build_tests");
        }
    }
    {
        const std::array<std::string_view, 3> args{"build", "--test", "bar"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "build --test bar succeeds");
        if (res) {
            const auto* cmd = std::get_if<BuildCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->test_filter == std::optional<std::string>{"bar"} &&
                           !cmd->build_tests,
                       "build --test bar sets test_filter");
        }
    }
    {
        const std::array<std::string_view, 2> args{"build", "--test=bar"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() &&
                       std::get<BuildCommand>(*res).test_filter ==
                           std::optional<std::string>{"bar"},
                   "build --test=bar sets test_filter");
    }
    {
        const std::array<std::string_view, 2> args{"build", "--all-targets"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() && std::get<BuildCommand>(*res).all_targets,
                   "build --all-targets");
    }
    {
        const std::array<std::string_view, 2> args{"build", "--bench"};
        ctx.expect(!parse_args(args).has_value(), "build --bench without value fails");
    }
    {
        const std::array<std::string_view, 2> args{"build", "--bench="};
        ctx.expect(!parse_args(args).has_value(), "build --bench= with empty value fails");
    }
    {
        const std::array<std::string_view, 2> args{"build", "--test"};
        ctx.expect(!parse_args(args).has_value(), "build --test without value fails");
    }
    {
        const std::array<std::string_view, 2> args{"build", "--test="};
        ctx.expect(!parse_args(args).has_value(), "build --test= with empty value fails");
    }
    {
        const std::array<std::string_view, 6> args{"run", "--example", "demo",
                                                   "--",  "-q",        "--locked"};
        const auto inv = parse_invocation(args);
        ctx.expect(inv.has_value(), "run --example demo -- -q --locked succeeds");
        if (inv) {
            ctx.expect(inv->global.verbosity == Verbosity::Normal && !inv->global.locked,
                       "global flags after -- are passed to child, not parsed by argo");
            const auto* cmd = std::get_if<RunCommand>(&inv->command);
            ctx.expect(cmd != nullptr && cmd->example == "demo" && cmd->program_args.size() == 2 &&
                           cmd->program_args[0] == "-q" && cmd->program_args[1] == "--locked",
                       "run forwards args after -- verbatim");
        }
    }
    {
        const std::array<std::string_view, 5> args{"run", "--bin", "a", "--example", "b"};
        ctx.expect(!parse_args(args).has_value(), "run rejects both --bin and --example");
    }
    {
        const std::array<std::string_view, 3> args{"check", "--jobs", "2"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() && std::get<CheckCommand>(*res).jobs == std::size_t{2},
                   "check --jobs 2");
    }
    {
        const std::array<std::string_view, 2> args{"clean", "-q"};
        const auto inv = parse_invocation(args);
        ctx.expect(inv.has_value() && std::holds_alternative<CleanCommand>(inv->command) &&
                       inv->global.verbosity == Verbosity::Quiet,
                   "clean -q");
    }
    {
        const std::array<std::string_view, 3> args{"test", "--jobs=6", "pool"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() && std::get<TestCommand>(*res).jobs == std::size_t{6} &&
                       std::get<TestCommand>(*res).filter == "pool",
                   "test --jobs=6 pool");
    }
    {
        const std::array<std::string_view, 3> args{"compdb", "--release", "-j2"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() &&
                       std::get<CompdbCommand>(*res).profile == BuildProfile::Release &&
                       std::get<CompdbCommand>(*res).jobs == std::size_t{2},
                   "compdb --release -j2");
    }

    // 5. `install` & `uninstall`
    {
        const std::array<std::string_view, 10> args{
            "install", "foo@1.2", "--git", "https://example.com/foo.git", "--tag", "v1.2", "--root",
            "/opt",    "--force", "-j4"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "install with git + tag + force succeeds");
        if (res) {
            const auto* cmd = std::get_if<InstallCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->package_spec == "foo@1.2" &&
                           cmd->git == "https://example.com/foo.git" && cmd->tag == "v1.2" &&
                           cmd->root == std::filesystem::path("/opt") && cmd->force &&
                           cmd->jobs == std::size_t{4},
                       "install fields match");
        }
    }
    {
        const std::array<std::string_view, 2> args{"install", "--list"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() && std::get<InstallCommand>(*res).list, "install --list");
    }
    {
        const std::array<std::string_view, 7> args{"install", "--git",    "u", "--tag",
                                                   "t",       "--branch", "b"};
        ctx.expect(!parse_args(args).has_value(), "install rejects >1 of --tag/--branch/--rev");
    }
    {
        const std::array<std::string_view, 5> args{"install", "--path", ".", "--git", "u"};
        ctx.expect(!parse_args(args).has_value(), "install rejects --path and --git");
    }
    {
        const std::array<std::string_view, 5> args{"uninstall", "pkg-a", "pkg-b", "--root", "/opt"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "uninstall succeeds");
        if (res) {
            const auto* cmd = std::get_if<UninstallCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->packages.size() == 2 &&
                           cmd->root == std::filesystem::path("/opt"),
                       "uninstall parses packages and root");
        }
    }
    {
        const std::array<std::string_view, 1> args{"uninstall"};
        ctx.expect(!parse_args(args).has_value(), "uninstall without package fails");
    }

    // 6. `fmt`, `clippy`, `tree`
    {
        const std::array<std::string_view, 5> args{"fmt", "--check", "--", "--verbose", "-n"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "fmt --check -- ... succeeds");
        if (res) {
            const auto* cmd = std::get_if<FmtCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->check && cmd->extra_args.size() == 2 &&
                           cmd->extra_args[0] == "--verbose",
                       "fmt parses --check and passthrough");
        }
    }
    {
        const std::array<std::string_view, 6> args{"clippy", "--release", "-j4",
                                                   "--fix",  "--",        "-warnings-as-errors=*"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "clippy succeeds");
        if (res) {
            const auto* cmd = std::get_if<ClippyCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->profile == BuildProfile::Release &&
                           cmd->jobs == std::size_t{4} && cmd->fix && !cmd->deny_warnings &&
                           cmd->extra_args.size() == 1 &&
                           cmd->extra_args[0] == "-warnings-as-errors=*",
                       "clippy parses profile, jobs, --fix, and passthrough");
        }
    }
    {
        const std::array<std::string_view, 2> args{"clippy", "--deny-warnings"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() && std::get<ClippyCommand>(*res).deny_warnings,
                   "clippy --deny-warnings sets deny_warnings");
    }
    {
        const std::array<std::string_view, 3> args{"clippy", "-D", "warnings"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() && std::get<ClippyCommand>(*res).deny_warnings,
                   "clippy -D warnings sets deny_warnings");
    }
    {
        const std::array<std::string_view, 2> args{"clippy", "-Dwarnings"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() && std::get<ClippyCommand>(*res).deny_warnings,
                   "clippy -Dwarnings sets deny_warnings");
    }
    {
        const std::array<std::string_view, 3> args{"clippy", "--all-targets", "--deny-warnings"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "clippy --all-targets --deny-warnings succeeds");
        if (res) {
            const auto* cmd = std::get_if<ClippyCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->all_targets && cmd->deny_warnings,
                       "clippy parses --all-targets and --deny-warnings");
        }
    }
    {
        const std::array<std::string_view, 3> args{"clippy", "-D", "bogus"};
        ctx.expect(!parse_args(args).has_value(), "clippy rejects invalid -D value");
    }
    {
        const std::array<std::string_view, 6> args{"tree", "--modules", "--depth",
                                                   "0",    "--dev",     "--build"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "tree succeeds");
        if (res) {
            const auto* cmd = std::get_if<TreeCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->modules && cmd->max_depth == std::size_t{0} &&
                           cmd->dev && cmd->build,
                       "tree parses --modules, --depth 0, --dev, --build");
        }
    }

    // 7. `add`, `remove`, `update`
    {
        const std::array<std::string_view, 5> args{"add", "--path", "../util", "--dev",
                                                   "--dry-run"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "add --path without spec succeeds");
        if (res) {
            const auto* cmd = std::get_if<AddCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->spec.empty() &&
                           cmd->path == std::filesystem::path("../util") && cmd->dev &&
                           cmd->dry_run,
                       "add --path allows omitted spec");
        }
    }
    {
        const std::array<std::string_view, 7> args{"add",      "serde@^1.0", "--registry", "local",
                                                   "--rename", "my_serde",   "--build"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "add registry dep succeeds");
        if (res) {
            const auto* cmd = std::get_if<AddCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->spec == "serde@^1.0" && cmd->registry == "local" &&
                           cmd->rename == "my_serde" && cmd->build,
                       "add parses spec, registry, rename, --build");
        }
    }
    {
        const std::array<std::string_view, 4> args{"add", "foo", "--dev", "--build"};
        ctx.expect(!parse_args(args).has_value(), "add rejects --dev and --build");
    }
    {
        const std::array<std::string_view, 8> args{"add",   "foo", "--git", "u",
                                                   "--tag", "v1",  "--rev", "abc"};
        ctx.expect(!parse_args(args).has_value(), "add rejects --tag and --rev");
    }
    {
        const std::array<std::string_view, 1> args{"add"};
        ctx.expect(!parse_args(args).has_value(), "add without spec or --path fails");
    }
    {
        const std::array<std::string_view, 5> args{"remove", "a", "b", "--dev", "--dry-run"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() && std::get<RemoveCommand>(*res).names.size() == 2 &&
                       std::get<RemoveCommand>(*res).dev && std::get<RemoveCommand>(*res).dry_run,
                   "remove parses multiple names and flags");
    }
    {
        const std::array<std::string_view, 4> args{"remove", "a", "--dev", "--build"};
        ctx.expect(!parse_args(args).has_value(), "remove rejects --dev and --build");
    }
    {
        const std::array<std::string_view, 6> args{"update",    "-p",    "foo",
                                                   "--precise", "1.2.3", "--dry-run"};
        const auto inv = parse_invocation(args);
        ctx.expect(inv.has_value(), "update succeeds");
        if (inv) {
            ctx.expect_eq(inv->global.packages.size(), std::size_t{1}, "update -p captured");
            const auto* cmd = std::get_if<UpdateCommand>(&inv->command);
            ctx.expect(cmd != nullptr && cmd->precise == "1.2.3" && cmd->dry_run,
                       "update parses --precise and --dry-run");
        }
    }

    // 8. `bench`, `publish`, `search`, `yank`
    {
        const std::array<std::string_view, 6> args{"bench", "-j4", "parse", "--", "--iters", "100"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "bench succeeds");
        if (res) {
            const auto* cmd = std::get_if<BenchCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->jobs == std::size_t{4} && cmd->filter == "parse" &&
                           cmd->bench_args.size() == 2 && cmd->bench_args[1] == "100",
                       "bench parses jobs, filter, and passthrough");
        }
    }
    {
        const std::array<std::string_view, 6> args{"publish",   "--registry",    "local",
                                                   "--dry-run", "--allow-dirty", "--no-verify"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "publish succeeds");
        if (res) {
            const auto* cmd = std::get_if<PublishCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->registry == "local" && cmd->dry_run &&
                           cmd->allow_dirty && cmd->no_verify,
                       "publish parses all flags");
        }
    }
    {
        const std::array<std::string_view, 6> args{"search", "semver",  "--registry",
                                                   "local",  "--limit", "5"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "search succeeds");
        if (res) {
            const auto* cmd = std::get_if<SearchCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->query == "semver" && cmd->registry == "local" &&
                           cmd->limit == std::size_t{5},
                       "search parses query, registry, and limit");
        }
    }
    {
        const std::array<std::string_view, 4> args{"search", "foo", "--limit", "0"};
        ctx.expect(!parse_args(args).has_value(), "search rejects --limit 0");
    }
    {
        const std::array<std::string_view, 7> args{"yank",       "--version", "1.0.0",    "--undo",
                                                   "--registry", "local",     "argo-json"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "yank succeeds");
        if (res) {
            const auto* cmd = std::get_if<YankCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->package == "argo-json" && cmd->version == "1.0.0" &&
                           cmd->undo && cmd->registry == "local",
                       "yank parses --version, --undo, --registry, and package");
        }
    }
    {
        const std::array<std::string_view, 2> args{"yank", "argo-json"};
        ctx.expect(!parse_args(args).has_value(), "yank without --version fails");
    }

    // 9. `deny` & `irim` (Slice 22)
    {
        const std::array<std::string_view, 4> args{"deny", "check", "licenses", "advisories"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "deny check licenses advisories succeeds");
        if (res) {
            const auto* cmd = std::get_if<DenyCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->categories.size() == 2 &&
                           cmd->categories[0] == "licenses" && cmd->categories[1] == "advisories",
                       "deny parses categories after optional 'check'");
        }
    }
    {
        const std::array<std::string_view, 2> args{"deny", "bogus"};
        ctx.expect(!parse_args(args).has_value(), "deny rejects unknown category");
    }
    {
        const std::array<std::string_view, 4> args{"irim", "-j4", "--asan-only", "pool"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "irim succeeds");
        if (res) {
            const auto* cmd = std::get_if<IrimCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->jobs == std::size_t{4} && cmd->asan_only &&
                           !cmd->tsan_only && cmd->filter == "pool",
                       "irim parses jobs, --asan-only, filter");
        }
    }
    {
        const std::array<std::string_view, 3> args{"irim", "--asan-only", "--tsan-only"};
        ctx.expect(!parse_args(args).has_value(), "irim rejects both --asan-only and --tsan-only");
    }

    // 10. Unknown subcommand
    {
        const std::array<std::string_view, 1> args{"wat"};
        ctx.expect(!parse_args(args).has_value(), "unknown subcommand fails");
    }

    // 11. v0.3-v0.5 global flags: features, CAS, PGO, and build --timings
    {
        const std::array<std::string_view, 10> args{"-F",
                                                    "simd,json",
                                                    "--features",
                                                    "tls crypto",
                                                    "--features=extra",
                                                    "--all-features",
                                                    "--no-default-features",
                                                    "--cas",
                                                    "build",
                                                    "--timings"};
        const auto inv = parse_invocation(args);
        ctx.expect(inv.has_value(), "features + --cas + build --timings succeed");
        if (inv) {
            ctx.expect_eq(inv->global.features.size(), std::size_t{5},
                          "features split across comma, space, and repeats");
            if (inv->global.features.size() == 5) {
                ctx.expect_eq(inv->global.features[0], std::string("simd"), "feat 0");
                ctx.expect_eq(inv->global.features[1], std::string("json"), "feat 1");
                ctx.expect_eq(inv->global.features[2], std::string("tls"), "feat 2");
                ctx.expect_eq(inv->global.features[3], std::string("crypto"), "feat 3");
                ctx.expect_eq(inv->global.features[4], std::string("extra"), "feat 4");
            }
            ctx.expect(inv->global.all_features, "--all-features parsed");
            ctx.expect(inv->global.no_default_features, "--no-default-features parsed");
            ctx.expect(inv->global.cas == std::optional<bool>{true}, "--cas sets true");
            const auto* b = std::get_if<BuildCommand>(&inv->command);
            ctx.expect(b != nullptr && b->timings, "build --timings sets timings=true");
        }
    }
    {
        const std::array<std::string_view, 2> args{"--no-cas", "build"};
        const auto inv = parse_invocation(args);
        ctx.expect(inv.has_value() && inv->global.cas == std::optional<bool>{false},
                   "--no-cas sets false");
    }
    {
        const std::array<std::string_view, 3> args{"--cas", "--no-cas", "build"};
        ctx.expect(!parse_invocation(args).has_value(), "rejects --cas and --no-cas together");
    }
    {
        const std::array<std::string_view, 3> args{"build", "--no-cas", "--cas"};
        ctx.expect(!parse_invocation(args).has_value(), "rejects --no-cas and --cas after subcmd");
    }
    {
        const std::array<std::string_view, 3> args{"--features", " , ", "build"};
        ctx.expect(!parse_invocation(args).has_value(), "rejects separator-only --features");
    }
    {
        const std::array<std::string_view, 2> args{"--pgo-generate", "build"};
        const auto inv = parse_invocation(args);
        ctx.expect(inv.has_value() && inv->global.pgo_generate && !inv->global.pgo_use.has_value(),
                   "--pgo-generate parsed");
    }
    {
        const std::array<std::string_view, 3> args{"build", "--pgo-use", "target/pgo.profdata"};
        const auto inv = parse_invocation(args);
        ctx.expect(inv.has_value() && !inv->global.pgo_generate &&
                       inv->global.pgo_use == std::filesystem::path("target/pgo.profdata"),
                   "--pgo-use <path> parsed");
    }
    {
        const std::array<std::string_view, 2> args{"build", "--pgo-use=pgo/dir"};
        const auto inv = parse_invocation(args);
        ctx.expect(inv.has_value() && inv->global.pgo_use == std::filesystem::path("pgo/dir"),
                   "--pgo-use=<path> parsed");
    }
    {
        const std::array<std::string_view, 4> args{"--pgo-generate", "--pgo-use", "pgo", "build"};
        ctx.expect(!parse_invocation(args).has_value(),
                   "rejects --pgo-generate and --pgo-use together");
    }
    {
        const std::array<std::string_view, 3> args{"--pgo-use=pgo", "--pgo-generate", "build"};
        ctx.expect(!parse_invocation(args).has_value(),
                   "rejects --pgo-use and --pgo-generate in reverse order");
    }

    // 12. `doctor`, `fix`, `watch`, `completions`, `doc`
    {
        const std::array<std::string_view, 2> args{"doctor", "-v"};
        const auto inv = parse_invocation(args);
        ctx.expect(inv.has_value() && std::holds_alternative<DoctorCommand>(inv->command) &&
                       inv->global.verbosity == Verbosity::Verbose,
                   "doctor -v succeeds");
    }
    {
        const std::array<std::string_view, 2> args{"doctor", "extra"};
        ctx.expect(!parse_args(args).has_value(), "doctor rejects unexpected argument");
    }
    {
        const std::array<std::string_view, 7> args{"fix", "--allow-dirty",       "--dry-run", "-j4",
                                                   "--",  "-checks=modernize-*", "--quiet"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "fix with all options + passthrough succeeds");
        if (res) {
            const auto* cmd = std::get_if<FixCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->allow_dirty && cmd->dry_run &&
                           cmd->jobs == std::size_t{4} && cmd->extra_args.size() == 2 &&
                           cmd->extra_args[0] == "-checks=modernize-*" &&
                           cmd->extra_args[1] == "--quiet",
                       "fix fields match");
        }
    }
    {
        const std::array<std::string_view, 2> args{"fix", "--bogus"};
        ctx.expect(!parse_args(args).has_value(), "fix rejects unknown option");
    }
    {
        const std::array<std::string_view, 1> args{"watch"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "watch defaults succeed");
        if (res) {
            const auto* cmd = std::get_if<WatchCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->subaction == "check" &&
                           cmd->debounce_ms == std::size_t{150} && !cmd->once &&
                           !cmd->jobs.has_value() && cmd->profile == BuildProfile::Debug,
                       "watch defaults match");
        }
    }
    {
        const std::array<std::string_view, 8> args{"watch", "-x",     "test",      "--debounce",
                                                   "250",   "--once", "--release", "-j6"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "watch with all options succeeds");
        if (res) {
            const auto* cmd = std::get_if<WatchCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->subaction == "test" &&
                           cmd->debounce_ms == std::size_t{250} && cmd->once &&
                           cmd->profile == BuildProfile::Release && cmd->jobs == std::size_t{6},
                       "watch options match");
        }
    }
    for (const std::string_view sub : {"check", "test", "build", "clippy", "fmt"}) {
        const std::array<std::string_view, 3> args{"watch", "-x", sub};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() && std::get<WatchCommand>(*res).subaction == sub,
                   "watch accepts valid -x subaction");
    }
    {
        const std::array<std::string_view, 3> args{"watch", "-x", "publish"};
        ctx.expect(!parse_args(args).has_value(), "watch rejects invalid -x subaction");
    }
    {
        const std::array<std::string_view, 3> args{"watch", "--debounce", "0"};
        ctx.expect(!parse_args(args).has_value(), "watch rejects --debounce 0");
    }
    for (const std::string_view sh : {"bash", "zsh", "fish", "powershell", "pwsh"}) {
        const std::array<std::string_view, 2> args{"completions", sh};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() && std::get<CompletionsCommand>(*res).shell == sh,
                   std::format("completions accepts valid shell '{}'", sh));
    }
    {
        const std::array<std::string_view, 1> args{"completions"};
        ctx.expect(!parse_args(args).has_value(), "completions rejects missing shell");
    }
    {
        const std::array<std::string_view, 2> args{"completions", "tcsh"};
        ctx.expect(!parse_args(args).has_value(), "completions rejects unsupported shell");
    }
    {
        const std::array<std::string_view, 3> args{"completions", "bash", "zsh"};
        ctx.expect(!parse_args(args).has_value(), "completions rejects extra positional arg");
    }
    {
        const std::array<std::string_view, 5> args{
            "doc", "--output", "out/docs", "--open", "-F",
        };
        ctx.expect(!parse_args(args).has_value(), "doc rejects dangling -F");
    }
    {
        const std::array<std::string_view, 6> args{"doc",    "--output", "out/docs",
                                                   "--open", "-F",       "simd"};
        const auto inv = parse_invocation(args);
        ctx.expect(inv.has_value(), "doc --output --open -F simd succeeds");
        if (inv) {
            const auto* cmd = std::get_if<DocCommand>(&inv->command);
            ctx.expect(cmd != nullptr && cmd->output == std::filesystem::path("out/docs") &&
                           cmd->open && inv->global.features.size() == 1 &&
                           inv->global.features[0] == "simd",
                       "doc options and global features parsed");
        }
    }
    {
        const std::array<std::string_view, 2> args{"doc", "--output=target/my-doc"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() &&
                       std::get<DocCommand>(*res).output ==
                           std::filesystem::path("target/my-doc") &&
                       !std::get<DocCommand>(*res).open,
                   "doc --output=<dir> parsed");
    }
    {
        const std::array<std::string_view, 7> args{"add",           "nlohmann/json",
                                                   "--tag",         "v3.11.3",
                                                   "--include-dir", "include",
                                                   "--rpath"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "add owner/repo --tag --include-dir --rpath succeeds");
        if (res) {
            const auto* cmd = std::get_if<AddCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->spec == "nlohmann/json" && cmd->tag == "v3.11.3" &&
                           cmd->include_dirs == std::vector<std::string>{"include"} && cmd->rpath,
                       "add parses GitHub shorthand + tag + bare metadata");
        }
    }
    {
        const std::array<std::string_view, 3> args{"add", "--git",
                                                   "https://github.com/nlohmann/json.git"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() && std::get<AddCommand>(*res).spec.empty() &&
                       std::get<AddCommand>(*res).git == "https://github.com/nlohmann/json.git",
                   "add --git <url> succeeds without explicit name");
    }
    {
        const std::array<std::string_view, 3> args{"add", "--xrepo", "fmt 11.x"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() && std::get<AddCommand>(*res).xrepo &&
                       std::get<AddCommand>(*res).spec == "fmt 11.x",
                   "add --xrepo parses cleanly");
    }
    {
        const std::array<std::string_view, 3> args{"add", "--sys", "openssl"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() && std::get<AddCommand>(*res).pkg_config &&
                       std::get<AddCommand>(*res).spec == "openssl",
                   "add --sys aliases --pkg-config");
    }
    {
        const std::array<std::string_view, 3> args{"remove", "--xrepo", "zlib"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() && std::get<RemoveCommand>(*res).xrepo &&
                       std::get<RemoveCommand>(*res).names == std::vector<std::string>{"zlib"},
                   "remove --xrepo parses cleanly");
    }
    {
        const std::array<std::string_view, 8> args{"fuzz",       "run",        "fuzz_toml",
                                                   "--max-time", "30",         "--runs",
                                                   "500",        "--build-only"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "fuzz run fuzz_toml --max-time 30 --runs 500 --build-only ok");
        if (res) {
            const auto* cmd = std::get_if<FuzzCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->target == "fuzz_toml" &&
                           cmd->max_total_time == std::size_t{30} &&
                           cmd->runs == std::size_t{500} && cmd->build_only && !cmd->list_only,
                       "fuzz options parsed accurately");
        }
    }
    {
        const std::array<std::string_view, 2> args{"fuzz", "list"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() && std::get<FuzzCommand>(*res).list_only,
                   "fuzz list sets list_only");
    }
    {
        const std::array<std::string_view, 2> args{"fetch", "--offline"};
        const auto inv = parse_invocation(args);
        ctx.expect(inv.has_value() && std::holds_alternative<FetchCommand>(inv->command) &&
                       inv->global.offline,
                   "fetch --offline parsed");
    }
    {
        const std::array<std::string_view, 4> args{"metadata", "--no-deps", "--format-version",
                                                   "1"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() && std::get<MetadataCommand>(*res).no_deps &&
                       std::get<MetadataCommand>(*res).format_version == 1,
                   "metadata --no-deps --format-version 1 parsed");
    }
    {
        // External `argo-<subcmd>` discovery in custom PATH
        auto tmp = argo::test::TempDir::create("ext_subcmd");
        ctx.expect(tmp.has_value(), "TempDir created for external subcommand test");
        if (tmp) {
#ifdef _WIN32
            const auto dir1 = tmp->path() / "bin1";
            const auto dir2 = tmp->path() / "bin2";
            ctx.expect(argo::fs::create_directories(dir1).has_value(), "mkdir bin1");
            ctx.expect(argo::fs::create_directories(dir2).has_value(), "mkdir bin2");

            const auto plugin_cmd = dir1 / "argo-hello.cmd";
            ctx.expect(argo::fs::write_text_file(plugin_cmd, "@echo off\r\necho hi\r\n").has_value(),
                       "wrote argo-hello.cmd script");
            const auto plugin_exe = dir2 / "argo-world.exe";
            ctx.expect(argo::fs::write_text_file(plugin_exe, "MZ").has_value(),
                       "wrote argo-world.exe stub");

            const std::string custom_path = dir1.string() + ";" + dir2.string();
            const std::array<std::string_view, 3> args{"hello", "--flag", "42"};
            const auto ext = resolve_external_subcommand(args, custom_path);
            ctx.expect(ext.has_value() && ext->name == "hello" && ext->executable == plugin_cmd &&
                           ext->forwarded_args == std::vector<std::string>{"--flag", "42"},
                       "resolve_external_subcommand locates argo-hello.cmd across ';' PATH");

            const auto exe_match = find_external_subcommand("world", custom_path);
            ctx.expect(exe_match.has_value() && *exe_match == plugin_exe,
                       "find_external_subcommand locates argo-world.exe in second PATH entry");

            // Traversal / invalid names rejected
            ctx.expect(!find_external_subcommand("../evil", custom_path).has_value(),
                       "rejects path traversal in external subcommand");
#else
            const auto plugin = tmp->path() / "argo-hello";
            ctx.expect(argo::fs::write_text_file(plugin, "#!/bin/sh\necho hi\n").has_value(),
                       "wrote argo-hello script");
            std::error_code ec;
            std::filesystem::permissions(plugin, std::filesystem::perms::owner_all, ec);
            ctx.expect(!ec, "chmod +x argo-hello");

            const std::array<std::string_view, 3> args{"hello", "--flag", "42"};
            const auto ext = resolve_external_subcommand(args, tmp->path().string());
            ctx.expect(ext.has_value() && ext->name == "hello" && ext->executable == plugin &&
                           ext->forwarded_args == std::vector<std::string>{"--flag", "42"},
                       "resolve_external_subcommand locates argo-hello and forwards args");

            // Traversal / invalid names rejected
            ctx.expect(!find_external_subcommand("../evil", tmp->path().string()).has_value(),
                       "rejects path traversal in external subcommand");
#endif
        }
    }
    {
        const auto help = usage_text();
        ctx.expect(help.find("--features") != std::string_view::npos &&
                       help.find("--cas") != std::string_view::npos &&
                       help.find("--pgo-use") != std::string_view::npos &&
                       help.find("doctor") != std::string_view::npos &&
                       help.find("ide") != std::string_view::npos &&
                       help.find("--vcs") != std::string_view::npos &&
                       help.find("--ide") != std::string_view::npos &&
                       help.find("fix") != std::string_view::npos &&
                       help.find("watch") != std::string_view::npos &&
                       help.find("completions") != std::string_view::npos &&
                       help.find("doc") != std::string_view::npos &&
                       help.find("bloat") != std::string_view::npos &&
                       help.find("migrate") != std::string_view::npos,
                   "usage_text documents all new flags and subcommands");
    }

    // 13. Issue #1: Subcommand -h/--help, `argo help <subcommand>`, and `usage_text_for`
    {
        constexpr std::array<std::string_view, 35> kAll35 = {
            "new",      "init",    "migrate", "build",   "run",      "check",  "clean",
            "test",     "bench",   "bloat",   "fuzz",    "compdb",   "install", "uninstall",
            "fmt",      "clippy",  "tree",    "add",     "remove",   "update", "fetch",
            "metadata", "publish", "search",  "yank",    "deny",     "irim",   "doctor",
            "ide",      "fix",     "watch",   "completions", "doc",  "version", "help",
        };
        for (const std::string_view sub : kAll35) {
            for (const std::string_view hf : {"--help", "-h"}) {
                const std::array<std::string_view, 2> args{sub, hf};
                const auto res = parse_args(args);
                ctx.expect(res.has_value() && std::holds_alternative<HelpCommand>(*res) &&
                               std::get<HelpCommand>(*res).subcommand ==
                                   std::optional<std::string>{std::string(sub)},
                           std::format("argo {} {} -> HelpCommand{{{}}}", sub, hf, sub));
            }
            {
                const std::array<std::string_view, 2> args{"help", sub};
                const auto res = parse_args(args);
                ctx.expect(res.has_value() && std::holds_alternative<HelpCommand>(*res) &&
                               std::get<HelpCommand>(*res).subcommand ==
                                   std::optional<std::string>{std::string(sub)},
                           std::format("argo help {} -> HelpCommand{{{}}}", sub, sub));
            }
            const auto doc = usage_text_for(sub);
            ctx.expect(doc.has_value() && !doc->empty() &&
                           doc->find("Usage:") != std::string_view::npos &&
                           doc->find("Options:") != std::string_view::npos &&
                           doc->find("Examples:") != std::string_view::npos,
                       std::format("usage_text_for({}) returns structured Cargo-style help", sub));
        }

        // Help after flags / positional args (and before `--`)
        {
            const std::array<std::string_view, 3> args{"test", "--release", "--help"};
            const auto res = parse_args(args);
            ctx.expect(res.has_value() && std::holds_alternative<HelpCommand>(*res) &&
                           std::get<HelpCommand>(*res).subcommand ==
                               std::optional<std::string>{"test"},
                       "test --release --help -> HelpCommand{\"test\"}");
        }
        {
            const std::array<std::string_view, 3> args{"fuzz", "fuzz_toml", "-h"};
            const auto res = parse_args(args);
            ctx.expect(res.has_value() && std::holds_alternative<HelpCommand>(*res) &&
                           std::get<HelpCommand>(*res).subcommand ==
                               std::optional<std::string>{"fuzz"},
                       "fuzz fuzz_toml -h -> HelpCommand{\"fuzz\"}");
        }
        {
            const std::array<std::string_view, 4> args{"test", "--help", "--", "--foo"};
            const auto res = parse_args(args);
            ctx.expect(res.has_value() && std::holds_alternative<HelpCommand>(*res) &&
                           std::get<HelpCommand>(*res).subcommand ==
                               std::optional<std::string>{"test"},
                       "test --help -- --foo -> HelpCommand{\"test\"}");
        }
        {
            const std::array<std::string_view, 4> args{"-v", "clippy", "--all-targets", "-h"};
            const auto inv = parse_invocation(args);
            ctx.expect(inv.has_value() && inv->global.verbosity == Verbosity::Verbose &&
                           std::holds_alternative<HelpCommand>(inv->command) &&
                           std::get<HelpCommand>(inv->command).subcommand ==
                               std::optional<std::string>{"clippy"},
                       "-v clippy --all-targets -h preserves global flags and yields HelpCommand");
        }

        // `argo help` error handling & external plugin non-interference
        {
            const std::array<std::string_view, 2> args{"help", "bogus"};
            const auto res = parse_args(args);
            ctx.expect(!res.has_value() && res.error() == "unknown command 'bogus'",
                       "argo help bogus returns unknown command error");
        }
        {
            const std::array<std::string_view, 3> args{"help", "build", "extra"};
            ctx.expect(!parse_args(args).has_value(),
                       "argo help build extra rejects extra positional arg");
        }
        {
            const std::array<std::string_view, 2> args{"help", "--bogus"};
            ctx.expect(!parse_args(args).has_value(), "argo help --bogus rejects unknown option");
        }
        {
            const std::array<std::string_view, 2> args{"bogus", "--help"};
            const auto res = parse_args(args);
            ctx.expect(!res.has_value() && res.error() == "unknown command 'bogus'",
                       "unknown subcommand --help returns unknown command for plugin fallback");
        }
        {
            const auto bad = usage_text_for("bogus");
            ctx.expect(!bad.has_value() && bad.error() == "unknown command 'bogus'",
                       "usage_text_for(\"bogus\") returns unknown command error");
        }

        // Subcommand help text content checks
        {
            const auto fuzz_help = usage_text_for("fuzz");
            ctx.expect(fuzz_help.has_value() &&
                           fuzz_help->find("list") != std::string_view::npos &&
                           fuzz_help->find("--list") != std::string_view::npos &&
                           fuzz_help->find("--build-only") != std::string_view::npos &&
                           fuzz_help->find("--max-time") != std::string_view::npos &&
                           fuzz_help->find("--runs") != std::string_view::npos &&
                           fuzz_help->find("--corpus") != std::string_view::npos &&
                           fuzz_help->find("-j") != std::string_view::npos &&
                           fuzz_help->find("libFuzzer") != std::string_view::npos,
                       "usage_text_for(\"fuzz\") documents all fuzz flags");
        }
        {
            const auto test_help = usage_text_for("test");
            ctx.expect(test_help.has_value() &&
                           test_help->find("-- <args...>") != std::string_view::npos,
                       "usage_text_for(\"test\") documents -- <args...>");
        }
        {
            const auto bench_help = usage_text_for("bench");
            ctx.expect(bench_help.has_value() &&
                           bench_help->find("--pin") != std::string_view::npos &&
                           bench_help->find("--repeat") != std::string_view::npos &&
                           bench_help->find("--save-baseline") != std::string_view::npos &&
                           bench_help->find("--baseline") != std::string_view::npos &&
                           bench_help->find("--fail-on-regression") != std::string_view::npos &&
                           bench_help->find("--format") != std::string_view::npos &&
                           bench_help->find("target/argo-bench/<name>.json") !=
                               std::string_view::npos &&
                           bench_help->find("bench-baselines") == std::string_view::npos &&
                           bench_help->find("-- <args...>") != std::string_view::npos,
                       "usage_text_for(\"bench\") documents pin, repeat, baselines, format, args");
        }
        {
            const auto bloat_help = usage_text_for("bloat");
            ctx.expect(bloat_help.has_value() &&
                           bloat_help->find("--release") != std::string_view::npos &&
                           bloat_help->find("--top") != std::string_view::npos &&
                           bloat_help->find("--group-by") != std::string_view::npos &&
                           bloat_help->find("--warn-symbol-size") != std::string_view::npos &&
                           bloat_help->find("--max-symbol-size") != std::string_view::npos &&
                           bloat_help->find("--format") != std::string_view::npos &&
                           bloat_help->find("--bin") != std::string_view::npos &&
                           bloat_help->find("-j") != std::string_view::npos,
                       "usage_text_for(\"bloat\") documents all bloat flags");
        }
        {
            const auto clippy_help = usage_text_for("clippy");
            ctx.expect(clippy_help.has_value() &&
                           clippy_help->find("--all-targets") != std::string_view::npos &&
                           clippy_help->find("src/") != std::string_view::npos &&
                           clippy_help->find("tests/") != std::string_view::npos &&
                           clippy_help->find("benches/") != std::string_view::npos &&
                           clippy_help->find("fuzz/") != std::string_view::npos,
                       "usage_text_for(\"clippy\") documents --all-targets coverage");
        }
        {
            const auto build_help = usage_text_for("build");
            ctx.expect(build_help.has_value() &&
                           build_help->find("--test <name>") != std::string_view::npos &&
                           build_help->find("--tests") != std::string_view::npos &&
                           build_help->find("--bench <name>") != std::string_view::npos &&
                           build_help->find("--benches") != std::string_view::npos &&
                           build_help->find("--all-targets") != std::string_view::npos &&
                           build_help->find("--timings") != std::string_view::npos &&
                           build_help->find("--pgo-generate") != std::string_view::npos &&
                           build_help->find("--pgo-use") != std::string_view::npos &&
                           build_help->find("--cas") != std::string_view::npos,
                       "usage_text_for(\"build\") documents targets, timings, PGO, and CAS");
        }

        // `-h`/`--help` AFTER `--` must be forwarded to child, NOT trigger HelpCommand
        {
            const std::array<std::string_view, 3> args{"run", "--", "--help"};
            const auto res = parse_args(args);
            ctx.expect(res.has_value() && std::holds_alternative<RunCommand>(*res) &&
                           std::get<RunCommand>(*res).program_args ==
                               std::vector<std::string>{"--help"},
                       "run -- --help forwards --help to child binary");
        }
        {
            const std::array<std::string_view, 3> args{"bench", "--", "--help"};
            const auto res = parse_args(args);
            ctx.expect(res.has_value() && std::holds_alternative<BenchCommand>(*res) &&
                           std::get<BenchCommand>(*res).bench_args ==
                               std::vector<std::string>{"--help"},
                       "bench -- --help forwards --help to benchmark binary");
        }
        {
            const std::array<std::string_view, 4> args{"fuzz", "fuzz_toml", "--", "--help"};
            const auto res = parse_args(args);
            ctx.expect(res.has_value() && std::holds_alternative<FuzzCommand>(*res) &&
                           std::get<FuzzCommand>(*res).target == "fuzz_toml" &&
                           std::get<FuzzCommand>(*res).extra_args ==
                               std::vector<std::string>{"--help"},
                       "fuzz target -- --help forwards --help to libFuzzer");
        }
    }

    // 14. Issue #5: `argo test -- <args...>` passthrough
    {
        const std::array<std::string_view, 4> args{"test", "--", "--foo", "--help"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "test -- --foo --help succeeds without triggering help");
        if (res) {
            const auto* cmd = std::get_if<TestCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->filter.empty() &&
                           cmd->test_args == std::vector<std::string>{"--foo", "--help"},
                       "test captures --foo --help in test_args");
        }
    }
    {
        const std::array<std::string_view, 8> args{"test", "--release", "-j4",    "parser",
                                                   "--",   "--nocapture", "-q",    "--locked"};
        const auto inv = parse_invocation(args);
        ctx.expect(inv.has_value(), "test with filter and passthrough global-like args succeeds");
        if (inv) {
            ctx.expect(inv->global.verbosity == Verbosity::Normal && !inv->global.locked,
                       "test passthrough does not parse global flags after --");
            const auto* cmd = std::get_if<TestCommand>(&inv->command);
            ctx.expect(cmd != nullptr && cmd->profile == BuildProfile::Release &&
                           cmd->jobs == std::size_t{4} && cmd->filter == "parser" &&
                           cmd->test_args ==
                               std::vector<std::string>{"--nocapture", "-q", "--locked"},
                       "test parses profile, jobs, filter, and verbatim test_args");
        }
    }
    {
        const std::array<std::string_view, 2> args{"test", "--"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() && std::holds_alternative<TestCommand>(*res) &&
                       std::get<TestCommand>(*res).test_args.empty(),
                   "test -- with no trailing args yields empty test_args");
    }

    // 15. Issue #7: `argo bench --pin <cpu-list>` and `--repeat <N>`
    {
        const std::array<std::string_view, 7> args{"bench", "--pin", "0-3", "--repeat",
                                                   "5",     "--",    "--foo"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "bench --pin 0-3 --repeat 5 -- --foo succeeds");
        if (res) {
            const auto* cmd = std::get_if<BenchCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->pin_cpus == std::optional<std::string>{"0-3"} &&
                           cmd->repeat == std::size_t{5} &&
                           cmd->bench_args == std::vector<std::string>{"--foo"},
                       "bench parses --pin, --repeat, and bench_args");
        }
    }
    {
        const std::array<std::string_view, 6> args{"bench", "--pin=0,2-5,7", "--repeat=3",
                                                   "parse", "--",            "--iters"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "bench --pin=... --repeat=... with filter succeeds");
        if (res) {
            const auto* cmd = std::get_if<BenchCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->pin_cpus == std::optional<std::string>{"0,2-5,7"} &&
                           cmd->repeat == std::size_t{3} && cmd->filter == "parse" &&
                           cmd->bench_args == std::vector<std::string>{"--iters"},
                       "bench parses equals-form --pin and --repeat");
        }
    }
    {
        const std::array<std::string_view, 1> args{"bench"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() && !std::get<BenchCommand>(*res).pin_cpus.has_value() &&
                       std::get<BenchCommand>(*res).repeat == std::size_t{1},
                   "bench defaults to pin_cpus=nullopt and repeat=1");
    }
    for (const std::string_view bad_pin :
         {"abc", "0,abc", "", "0,", ",0", "0,,2", "-3", "0-", "0-1-2", "5-2", "0 1"}) {
        const std::array<std::string_view, 3> args{"bench", "--pin", bad_pin};
        ctx.expect(!parse_args(args).has_value(),
                   std::format("bench rejects invalid --pin '{}'", bad_pin));
    }
    for (const std::string_view bad_rep : {"0", "-1", "abc", ""}) {
        const std::array<std::string_view, 3> args{"bench", "--repeat", bad_rep};
        ctx.expect(!parse_args(args).has_value(),
                   std::format("bench rejects invalid --repeat '{}'", bad_rep));
    }

    // 16. Issue #11: `argo bench` baseline/regression/format flags & `argo bloat` subcommand
    {
        const std::array<std::string_view, 1> args{"bench"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "bench defaults succeed");
        if (res) {
            const auto* cmd = std::get_if<BenchCommand>(&*res);
            ctx.expect(cmd != nullptr && !cmd->save_baseline.has_value() &&
                           !cmd->baseline.has_value() &&
                           !cmd->fail_on_regression_pct.has_value() && cmd->format == "text",
                       "bench baseline/format defaults match");
        }
    }
    {
        const std::array<std::string_view, 5> args{"bench", "--save-baseline", "main", "--format",
                                                   "json"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "bench --save-baseline main --format json succeeds");
        if (res) {
            const auto* cmd = std::get_if<BenchCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->save_baseline == std::optional<std::string>{"main"} &&
                           !cmd->baseline.has_value() && !cmd->fail_on_regression_pct.has_value() &&
                           cmd->format == "json",
                       "bench parses --save-baseline and --format json");
        }
    }
    {
        const std::array<std::string_view, 3> args{"bench", "--save-baseline=v1.2.0",
                                                   "--format=text"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() &&
                       std::get<BenchCommand>(*res).save_baseline ==
                           std::optional<std::string>{"v1.2.0"} &&
                       std::get<BenchCommand>(*res).format == "text",
                   "bench parses equals-form --save-baseline and --format");
    }
    {
        const std::array<std::string_view, 7> args{"bench",
                                                   "--baseline",
                                                   "main",
                                                   "--fail-on-regression",
                                                   "5%",
                                                   "--format",
                                                   "json"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "bench --baseline --fail-on-regression 5% --format json ok");
        if (res) {
            const auto* cmd = std::get_if<BenchCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->baseline == std::optional<std::string>{"main"} &&
                           cmd->fail_on_regression_pct.has_value() &&
                           std::abs(*cmd->fail_on_regression_pct - 5.0) < 1e-9 &&
                           cmd->format == "json",
                       "bench parses --baseline, --fail-on-regression 5%, and --format");
        }
    }
    {
        const std::array<std::string_view, 3> args{"bench", "--baseline=main",
                                                   "--fail-on-regression=2.5%"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() &&
                       std::get<BenchCommand>(*res).fail_on_regression_pct.has_value() &&
                       std::abs(*std::get<BenchCommand>(*res).fail_on_regression_pct - 2.5) < 1e-9,
                   "bench parses --fail-on-regression=2.5%");
    }
    {
        const std::array<std::string_view, 5> args{"bench", "--baseline", "main",
                                                   "--fail-on-regression", "5"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() &&
                       std::get<BenchCommand>(*res).fail_on_regression_pct.has_value() &&
                       std::abs(*std::get<BenchCommand>(*res).fail_on_regression_pct - 5.0) < 1e-9,
                   "bench parses bare numeric --fail-on-regression 5");
    }
    {
        const std::array<std::string_view, 5> args{"bench", "--baseline", "main",
                                                   "--fail-on-regression", "0%"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() &&
                       std::get<BenchCommand>(*res).fail_on_regression_pct.has_value() &&
                       std::abs(*std::get<BenchCommand>(*res).fail_on_regression_pct) < 1e-9,
                   "bench accepts non-negative zero --fail-on-regression 0%");
    }
    {
        const std::array<std::string_view, 5> args{"bench", "--save-baseline", "a", "--baseline",
                                                   "b"};
        ctx.expect(!parse_args(args).has_value(),
                   "bench rejects --save-baseline combined with --baseline");
    }
    {
        const std::array<std::string_view, 3> args{"bench", "--fail-on-regression", "5%"};
        ctx.expect(!parse_args(args).has_value(),
                   "bench rejects --fail-on-regression without --baseline");
    }
    for (const std::string_view bad_name : {"", ".", "..", "a/b", "a\\b", "foo..bar", "../evil"}) {
        const std::array<std::string_view, 3> save_args{"bench", "--save-baseline", bad_name};
        ctx.expect(!parse_args(save_args).has_value(),
                   std::format("bench rejects invalid --save-baseline '{}'", bad_name));
        const std::array<std::string_view, 3> base_args{"bench", "--baseline", bad_name};
        ctx.expect(!parse_args(base_args).has_value(),
                   std::format("bench rejects invalid --baseline '{}'", bad_name));
    }
    {
        const std::array<std::string_view, 2> args{"bench", "--save-baseline="};
        ctx.expect(!parse_args(args).has_value(), "bench rejects empty --save-baseline=");
    }
    for (const std::string_view bad_pct :
         {"-1", "-5%", "-0.5%", "nan", "NaN", "inf", "-inf", "%", ".", ".%", "5%%", "1.2.3",
          "abc", ""}) {
        const std::array<std::string_view, 5> args{"bench", "--baseline", "main",
                                                   "--fail-on-regression", bad_pct};
        ctx.expect(!parse_args(args).has_value(),
                   std::format("bench rejects invalid --fail-on-regression '{}'", bad_pct));
    }
    for (const std::string_view bad_fmt : {"xml", "yaml", ""}) {
        const std::array<std::string_view, 3> args{"bench", "--format", bad_fmt};
        ctx.expect(!parse_args(args).has_value(),
                   std::format("bench rejects invalid --format '{}'", bad_fmt));
    }

    // `bloat` subcommand parsing & validation
    {
        const std::array<std::string_view, 1> args{"bloat"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "bloat defaults succeed");
        if (res) {
            const auto* cmd = std::get_if<BloatCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->profile == BuildProfile::Debug &&
                           !cmd->jobs.has_value() && cmd->top_n == std::size_t{20} &&
                           cmd->group_by == "symbol" && !cmd->warn_symbol_size.has_value() &&
                           !cmd->max_symbol_size.has_value() && cmd->format == "text" &&
                           !cmd->bin.has_value(),
                       "bloat default fields match");
        }
    }
    {
        const std::array<std::string_view, 16> args{"bloat",
                                                    "--release",
                                                    "--top",
                                                    "10",
                                                    "--group-by",
                                                    "namespace",
                                                    "--warn-symbol-size",
                                                    "16K",
                                                    "--max-symbol-size",
                                                    "32K",
                                                    "--format",
                                                    "json",
                                                    "--bin",
                                                    "my-app",
                                                    "-j",
                                                    "4"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "bloat with all options succeeds");
        if (res) {
            const auto* cmd = std::get_if<BloatCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->profile == BuildProfile::Release &&
                           cmd->jobs == std::size_t{4} && cmd->top_n == std::size_t{10} &&
                           cmd->group_by == "namespace" &&
                           cmd->warn_symbol_size == std::optional<std::string>{"16K"} &&
                           cmd->max_symbol_size == std::optional<std::string>{"32K"} &&
                           cmd->format == "json" &&
                           cmd->bin == std::optional<std::string>{"my-app"},
                       "bloat parses all flags accurately");
        }
    }
    {
        const std::array<std::string_view, 8> args{"bloat",
                                                   "--top=5",
                                                   "--group-by=symbol",
                                                   "--warn-symbol-size=8K",
                                                   "--max-symbol-size=64K",
                                                   "--format=text",
                                                   "--bin=cli",
                                                   "--jobs=2"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "bloat equals-form options succeed");
        if (res) {
            const auto* cmd = std::get_if<BloatCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->top_n == std::size_t{5} &&
                           cmd->group_by == "symbol" &&
                           cmd->warn_symbol_size == std::optional<std::string>{"8K"} &&
                           cmd->max_symbol_size == std::optional<std::string>{"64K"} &&
                           cmd->format == "text" && cmd->bin == std::optional<std::string>{"cli"} &&
                           cmd->jobs == std::size_t{2},
                       "bloat parses equals-form options accurately");
        }
    }
    {
        const std::array<std::string_view, 2> args{"bloat", "--help"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() && std::holds_alternative<HelpCommand>(*res) &&
                       std::get<HelpCommand>(*res).subcommand ==
                           std::optional<std::string>{"bloat"},
                   "bloat --help -> HelpCommand{\"bloat\"}");
    }
    {
        const std::array<std::string_view, 2> args{"help", "bloat"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() && std::holds_alternative<HelpCommand>(*res) &&
                       std::get<HelpCommand>(*res).subcommand ==
                           std::optional<std::string>{"bloat"},
                   "help bloat -> HelpCommand{\"bloat\"}");
    }
    for (const std::string_view bad_top : {"0", "-1", "abc", ""}) {
        const std::array<std::string_view, 3> args{"bloat", "--top", bad_top};
        ctx.expect(!parse_args(args).has_value(),
                   std::format("bloat rejects invalid --top '{}'", bad_top));
    }
    {
        const std::array<std::string_view, 3> args{"bloat", "--group-by", "file"};
        ctx.expect(!parse_args(args).has_value(), "bloat rejects invalid --group-by");
    }
    {
        const std::array<std::string_view, 3> args{"bloat", "--format", "yaml"};
        ctx.expect(!parse_args(args).has_value(), "bloat rejects invalid --format");
    }
    {
        const std::array<std::string_view, 2> args{"bloat", "--warn-symbol-size="};
        ctx.expect(!parse_args(args).has_value(), "bloat rejects empty --warn-symbol-size=");
    }
    {
        const std::array<std::string_view, 2> args{"bloat", "--max-symbol-size"};
        ctx.expect(!parse_args(args).has_value(), "bloat rejects missing --max-symbol-size value");
    }
    {
        const std::array<std::string_view, 2> args{"bloat", "--bogus"};
        ctx.expect(!parse_args(args).has_value(), "bloat rejects unknown flag");
    }
    {
        const std::array<std::string_view, 2> args{"bloat", "extra"};
        ctx.expect(!parse_args(args).has_value(), "bloat rejects unexpected positional argument");
    }

    // 17. `argo migrate` subcommand parsing & validation
    {
        const std::array<std::string_view, 1> args{"migrate"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "migrate defaults succeed");
        if (res) {
            const auto* cmd = std::get_if<MigrateCommand>(&*res);
            ctx.expect(cmd != nullptr && !cmd->from.has_value() && !cmd->output.has_value() &&
                           !cmd->dry_run && !cmd->force && !cmd->deps_only && !cmd->no_configure &&
                           cmd->edition.empty(),
                       "migrate default fields match");
        }
    }
    {
        const std::array<std::string_view, 3> args{"migrate", "--from", "cmake"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "migrate --from cmake succeeds");
        if (res) {
            const auto* cmd = std::get_if<MigrateCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->from == std::filesystem::path("cmake") &&
                           !cmd->deps_only && !cmd->dry_run,
                       "migrate --from cmake parsed");
        }
    }
    {
        const std::array<std::string_view, 5> args{"migrate", "--from", "vcpkg.json", "--deps-only",
                                                   "--dry-run"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "migrate --from vcpkg.json --deps-only --dry-run succeeds");
        if (res) {
            const auto* cmd = std::get_if<MigrateCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->from == std::filesystem::path("vcpkg.json") &&
                           cmd->deps_only && cmd->dry_run && !cmd->force && !cmd->no_configure,
                       "migrate parses --from vcpkg.json --deps-only --dry-run");
        }
    }
    {
        const std::array<std::string_view, 9> args{"migrate",        "--output",    "out/Argo.toml",
                                                   "--force",        "--no-configure", "--edition",
                                                   "17",             "--from",      "meson"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "migrate with --output --force --no-configure --edition 17 ok");
        if (res) {
            const auto* cmd = std::get_if<MigrateCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->from == std::filesystem::path("meson") &&
                           cmd->output == std::filesystem::path("out/Argo.toml") && cmd->force &&
                           cmd->no_configure && cmd->edition == "17",
                       "migrate parses --output, --force, --no-configure, --edition 17");
        }
    }
    {
        const std::array<std::string_view, 4> args{"migrate", "-o", "custom.toml", "--edition=20"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "migrate -o custom.toml --edition=20 succeeds");
        if (res) {
            const auto* cmd = std::get_if<MigrateCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->output == std::filesystem::path("custom.toml") &&
                           cmd->edition == "20",
                       "migrate parses -o and --edition=");
        }
    }
    for (const std::string_view ed : {"11", "14", "17", "20", "23", "26"}) {
        const std::array<std::string_view, 3> args{"migrate", "--edition", ed};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() && std::get<MigrateCommand>(*res).edition == ed,
                   std::format("migrate accepts --edition {}", ed));
    }
    for (const std::string_view bad_ed : {"98", "25", "03", "c++17", ""}) {
        const std::array<std::string_view, 3> args{"migrate", "--edition", bad_ed};
        ctx.expect(!parse_args(args).has_value(),
                   std::format("migrate rejects invalid --edition '{}'", bad_ed));
    }
    {
        const std::array<std::string_view, 2> args{"migrate", "--edition"};
        ctx.expect(!parse_args(args).has_value(), "migrate rejects missing --edition value");
    }
    {
        const std::array<std::string_view, 2> args{"migrate", "--from"};
        ctx.expect(!parse_args(args).has_value(), "migrate rejects missing --from value");
    }
    {
        const std::array<std::string_view, 2> args{"migrate", "-o"};
        ctx.expect(!parse_args(args).has_value(), "migrate rejects missing -o value");
    }
    {
        const std::array<std::string_view, 2> args{"migrate", "--output="};
        ctx.expect(!parse_args(args).has_value(), "migrate rejects empty --output=");
    }
    {
        const std::array<std::string_view, 2> args{"migrate", "--bogus"};
        ctx.expect(!parse_args(args).has_value(), "migrate rejects unknown option");
    }
    {
        const std::array<std::string_view, 2> args{"migrate", "extra"};
        ctx.expect(!parse_args(args).has_value(), "migrate rejects unexpected positional argument");
    }
    {
        const std::array<std::string_view, 2> args{"migrate", "--help"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() && std::holds_alternative<HelpCommand>(*res) &&
                       std::get<HelpCommand>(*res).subcommand ==
                           std::optional<std::string>{"migrate"},
                   "migrate --help -> HelpCommand{\"migrate\"}");
    }
    {
        const auto mh = usage_text_for("migrate");
        ctx.expect(mh.has_value() && mh->find("--from") != std::string_view::npos &&
                       mh->find("--output") != std::string_view::npos &&
                       mh->find("--dry-run") != std::string_view::npos &&
                       mh->find("--force") != std::string_view::npos &&
                       mh->find("--deps-only") != std::string_view::npos &&
                       mh->find("--no-configure") != std::string_view::npos &&
                       mh->find("--edition") != std::string_view::npos,
                   "usage_text_for(\"migrate\") documents all migrate flags");
    }

    return ctx.summary();
}
