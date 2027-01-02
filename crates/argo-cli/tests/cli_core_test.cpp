import std;
import argo.test;
import argo.build.ide;
import argo.cli;
import argo.cmd.scaffold;
import argo.toolchain;
import argo.ui;

int main() {
    argo::test::Context ctx;
    using argo::cli::AddCommand;
    using argo::cli::BenchCommand;
    using argo::cli::BuildCommand;
    using argo::cli::CheckCommand;
    using argo::cli::CleanCommand;
    using argo::cli::ClippyCommand;
    using argo::cli::CompdbCommand;
    using argo::cli::DenyCommand;
    using argo::cli::FmtCommand;
    using argo::cli::HelpCommand;
    using argo::cli::IdeCommand;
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
    using argo::cli::usage_text_for;
    using argo::cli::VersionCommand;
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
        if (inv) {
            const auto& cmd = std::get<CleanCommand>(inv->command);
            ctx.expect(!cmd.cache && !cmd.std_cache && !cmd.cas,
                       "clean -q defaults all cache flags to false");
        }
    }
    {
        const std::array<std::string_view, 2> args{"clean", "--cache"};
        const auto inv = parse_invocation(args);
        ctx.expect(inv.has_value() && std::holds_alternative<CleanCommand>(inv->command),
                   "clean --cache succeeds");
        if (inv) {
            const auto& cmd = std::get<CleanCommand>(inv->command);
            ctx.expect(cmd.cache && !cmd.std_cache && !cmd.cas && !inv->global.cas.has_value(),
                       "clean --cache sets cache=true only");
        }
    }
    {
        const std::array<std::string_view, 2> args{"clean", "--std-cache"};
        const auto inv = parse_invocation(args);
        ctx.expect(inv.has_value() && std::holds_alternative<CleanCommand>(inv->command),
                   "clean --std-cache succeeds");
        if (inv) {
            const auto& cmd = std::get<CleanCommand>(inv->command);
            ctx.expect(!cmd.cache && cmd.std_cache && !cmd.cas && !inv->global.cas.has_value(),
                       "clean --std-cache sets std_cache=true only");
        }
    }
    {
        const std::array<std::string_view, 2> args{"clean", "--cas"};
        const auto inv = parse_invocation(args);
        ctx.expect(inv.has_value() && std::holds_alternative<CleanCommand>(inv->command),
                   "clean --cas succeeds");
        if (inv) {
            const auto& cmd = std::get<CleanCommand>(inv->command);
            ctx.expect(!cmd.cache && !cmd.std_cache && cmd.cas && !inv->global.cas.has_value(),
                       "clean --cas sets CleanCommand::cas=true without consuming global --cas");
        }
    }
    {
        const std::array<std::string_view, 4> args{"clean", "--std-cache", "--cas", "-v"};
        const auto inv = parse_invocation(args);
        ctx.expect(inv.has_value() && std::holds_alternative<CleanCommand>(inv->command),
                   "clean --std-cache --cas -v succeeds");
        if (inv) {
            const auto& cmd = std::get<CleanCommand>(inv->command);
            ctx.expect(!cmd.cache && cmd.std_cache && cmd.cas &&
                           inv->global.verbosity == Verbosity::Verbose &&
                           !inv->global.cas.has_value(),
                       "clean --std-cache --cas -v combines cache flags and global verbosity");
        }
    }
    {
        const std::array<std::string_view, 2> args{"clean", "--bogus"};
        ctx.expect(!parse_args(args).has_value(), "clean rejects unknown option");
    }
    {
        const std::array<std::string_view, 2> args{"clean", "extra"};
        ctx.expect(!parse_args(args).has_value(), "clean rejects unexpected positional arg");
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

    return ctx.summary();
}
