#include <csignal>

import std;
import argo.build;
import argo.build.plan;
import argo.cli;
import argo.cli.completions;
import argo.cmd.scaffold;
import argo.features;
import argo.fs;
import argo.git_source;
import argo.global_config;
import argo.json;
import argo.manifest;
import argo.pool;
import argo.process;
import argo.process.native;
import argo.registry;
import argo.resolver;
import argo.semver;
import argo.toolchain;
import argo.toolchain.clang_cl;
import argo.toolchain.gcc;
import argo.toolchain.msvc;
import argo.toolchain.vs_env;
import argo.ui;
import argo.watch;

namespace {

volatile std::sig_atomic_t g_sigint_received = 0;
std::atomic<argo::watch::NativeFileWatcher*> g_active_watcher{nullptr};

void handle_sigint(int) noexcept {
    g_sigint_received = 1;
    if (auto* watcher = g_active_watcher.load(std::memory_order_acquire); watcher != nullptr) {
        watcher->request_stop();
    }
}

class ScopedSigIntGuard {
  public:
    ScopedSigIntGuard() noexcept {
        g_sigint_received = 0;
        prev_ = std::signal(SIGINT, handle_sigint);
    }
    ~ScopedSigIntGuard() {
        std::signal(SIGINT, prev_);
    }
    ScopedSigIntGuard(const ScopedSigIntGuard&) = delete;
    ScopedSigIntGuard& operator=(const ScopedSigIntGuard&) = delete;

    [[nodiscard]] bool interrupted() const noexcept {
        return g_sigint_received != 0;
    }

  private:
    void (*prev_)(int) = SIG_DFL;
};

class ScopedActiveWatcher {
  public:
    explicit ScopedActiveWatcher(argo::watch::NativeFileWatcher* watcher) noexcept {
        g_active_watcher.store(watcher, std::memory_order_release);
    }
    ~ScopedActiveWatcher() {
        g_active_watcher.store(nullptr, std::memory_order_release);
    }
    ScopedActiveWatcher(const ScopedActiveWatcher&) = delete;
    ScopedActiveWatcher& operator=(const ScopedActiveWatcher&) = delete;
};

template <typename T> using Result = std::expected<T, std::string>;

constexpr std::string_view kArgoVersion = "argo 0.1.0 (C++23)";

[[nodiscard]] std::vector<std::string_view> collect_args(int argc, char* argv[]) {
    const std::span<char*> raw(argv, static_cast<std::size_t>(argc));
    std::vector<std::string_view> args;
    if (raw.size() <= 1) {
        return args;
    }
    args.reserve(raw.size() - 1);
    for (const char* arg : raw.subspan(1)) {
        args.emplace_back(arg);
    }
    return args;
}

[[nodiscard]] Result<std::filesystem::path> current_working_dir() {
    std::error_code ec;
    auto cwd = std::filesystem::current_path(ec);
    if (ec) {
        return std::unexpected(std::format("failed to read current directory: {}", ec.message()));
    }
    return cwd;
}

[[nodiscard]] std::string_view kind_label(argo::cmd::ProjectKind kind) noexcept {
    switch (kind) {
    case argo::cmd::ProjectKind::Bin:
        return "binary (application)";
    case argo::cmd::ProjectKind::Lib:
        return "library";
    }
    return "unknown";
}

[[nodiscard]] std::string_view profile_summary(argo::toolchain::BuildProfile profile) noexcept {
    return (profile == argo::toolchain::BuildProfile::Release) ? "optimized"
                                                               : "unoptimized + debuginfo";
}

[[nodiscard]] std::optional<std::string> read_env(const char* name) {
    const char* val = std::getenv(name);
    if (val == nullptr || val[0] == '\0') {
        return std::nullopt;
    }
    return std::string(val);
}

[[nodiscard]] std::filesystem::path resolve_global_cache_root() {
    if (const auto env_cache = read_env("ARGO_CACHE_DIR")) {
        const std::string_view val(*env_cache);
        if (val != "off" && val != "none" && val != "0") {
            return std::filesystem::path(val);
        }
    }
#ifdef _WIN32
    if (const auto local_app_data = read_env("LOCALAPPDATA")) {
        return std::filesystem::path(*local_app_data) / "argo" / "cache";
    }
    if (const auto userprofile = read_env("USERPROFILE")) {
        return std::filesystem::path(*userprofile) / ".argo" / "cache";
    }
    if (const auto xdg = read_env("XDG_CACHE_HOME")) {
        return std::filesystem::path(*xdg) / "argo";
    }
    if (const auto home = read_env("HOME")) {
        return std::filesystem::path(*home) / ".cache" / "argo";
    }
    std::error_code ec;
    if (const auto tmp = std::filesystem::temp_directory_path(ec); !ec && !tmp.empty()) {
        return tmp / "argo-cache";
    }
    return std::filesystem::path(".cache") / "argo";
#else
    if (const auto xdg = read_env("XDG_CACHE_HOME")) {
        return std::filesystem::path(*xdg) / "argo";
    }
    if (const auto home = read_env("HOME")) {
        return std::filesystem::path(*home) / ".cache" / "argo";
    }
    return std::filesystem::path(".cache") / "argo";
#endif
}

[[nodiscard]] bool edition_uses_cxx_modules(std::string_view edition) noexcept {
    if (edition.empty()) {
        return true; // default edition is C++23
    }
    int year = 0;
    const char* const begin = edition.data();
    const char* const end = edition.data() + edition.size();
    const auto [ptr, ec] = std::from_chars(begin, end, year);
    return ec == std::errc{} && ptr == end && year >= 20;
}

[[nodiscard]] bool member_uses_cxx_modules(const argo::manifest::Manifest& manifest,
                                           std::span<const std::filesystem::path> files) {
    if (edition_uses_cxx_modules(manifest.package.edition)) {
        return true;
    }
    for (const auto& f : files) {
        const auto ext = f.extension();
        if (ext == ".cppm" || ext == ".ixx") {
            return true;
        }
        if (const auto text = argo::fs::read_text_file(f)) {
            if (text->find("import std;") != std::string::npos ||
                text->find("import std.compat;") != std::string::npos) {
                return true;
            }
        }
    }
    return false;
}

[[nodiscard]] Result<std::filesystem::path>
resolve_install_root(const std::optional<std::filesystem::path>& cli_root) {
    if (cli_root) {
        return *cli_root;
    }
    if (const auto env_root = read_env("ARGO_INSTALL_ROOT")) {
        return std::filesystem::path(*env_root);
    }
#ifdef _WIN32
    if (const auto argo_home = read_env("ARGO_HOME")) {
        return std::filesystem::path(*argo_home);
    }
    if (const auto userprofile = read_env("USERPROFILE")) {
        return std::filesystem::path(*userprofile) / ".argo";
    }
    if (const auto home = read_env("HOME")) {
        return std::filesystem::path(*home) / ".argo";
    }
    return std::unexpected(
        "USERPROFILE/ARGO_HOME/ARGO_INSTALL_ROOT is not set; pass '--root <dir>' to specify "
        "install prefix");
#else
    if (const auto home = read_env("HOME")) {
        return std::filesystem::path(*home) / ".local";
    }
    return std::unexpected(
        "HOME/ARGO_INSTALL_ROOT is not set; pass '--root <dir>' to specify install prefix");
#endif
}

class VerboseProcessRunner final : public argo::process::ProcessRunner {
  public:
    explicit VerboseProcessRunner(const argo::ui::Reporter* reporter = nullptr) noexcept
        : reporter_(reporter) {}

    [[nodiscard]] std::expected<argo::process::ProcessResult, std::string>
    run(const argo::process::CommandSpec& spec) override {
        if (reporter_ != nullptr && reporter_->verbosity() == argo::ui::Verbosity::Verbose &&
            !spec.args.empty()) {
            std::scoped_lock lock(log_mtx_);
            for (const std::string_view key : {"LD_LIBRARY_PATH", "DYLD_LIBRARY_PATH", "PATH"}) {
                if (const auto it = spec.env_overrides.find(std::string(key));
                    it != spec.env_overrides.end()) {
                    reporter_->detail(std::format("{}={}", it->first, it->second));
                }
            }
            reporter_->command(spec.args);
        }
        return inner_.run(spec);
    }

  private:
    const argo::ui::Reporter* reporter_ = nullptr;
    argo::process::NativeProcessRunner inner_{};
    std::mutex log_mtx_{};
};

struct Dispatcher {
    std::filesystem::path cwd;
    argo::cli::GlobalOptions global;
    const argo::ui::Reporter& reporter;
    argo::process::ProcessRunner& runner;

    void emit_workspace_warnings(const argo::build::LoadedWorkspace& ws) const {
        std::set<std::string, std::less<>> seen;
        auto emit = [&](const argo::manifest::Manifest& m, const std::filesystem::path& dir) {
            for (const auto& w : m.warnings) {
                const std::string msg = std::format("{}: {}", (dir / "Argo.toml").string(), w);
                if (seen.insert(msg).second) {
                    reporter.warning(msg);
                }
            }
        };
        if (ws.is_virtual) {
            if (const auto root_m = argo::manifest::load_manifest(ws.root_dir)) {
                emit(*root_m, ws.root_dir);
            }
        }
        for (const auto& member : ws.members) {
            emit(member.manifest, member.root_dir);
        }
    }

    [[nodiscard]] Result<argo::build::LoadedWorkspace>
    load_ws(const std::filesystem::path& dir) const {
        auto ws = argo::build::load_workspace(dir);
        if (!ws) {
            return std::unexpected(ws.error());
        }
        emit_workspace_warnings(*ws);
        return ws;
    }

    [[nodiscard]] Result<argo::config::GlobalConfig>
    load_config(const std::filesystem::path& ws_dir) const {
        return argo::config::load_global_config(ws_dir);
    }

    [[nodiscard]] std::string
    effective_toolchain_name(const argo::config::GlobalConfig& cfg) const {
        if (global.toolchain) {
            return *global.toolchain;
        }
        if (!cfg.toolchain.empty()) {
            return cfg.toolchain;
        }
#ifdef _WIN32
        return {};
#else
        return "clang";
#endif
    }

    [[nodiscard]] std::string effective_wrapper(const argo::config::GlobalConfig& cfg) const {
        if (global.wrapper) {
            return *global.wrapper;
        }
        return cfg.wrapper;
    }

    [[nodiscard]] std::string effective_target() const {
        if (global.target) {
            return *global.target;
        }
        if (const auto env_t = read_env("ARGO_TARGET")) {
            return *env_t;
        }
        return {};
    }

    [[nodiscard]] std::size_t effective_jobs(std::optional<std::size_t> cli_jobs,
                                             const argo::config::GlobalConfig& cfg) const noexcept {
        if (cli_jobs) {
            return *cli_jobs;
        }
        if (cfg.jobs) {
            return *cfg.jobs;
        }
        return argo::pool::default_job_count();
    }

    [[nodiscard]] Result<std::unique_ptr<argo::toolchain::Toolchain>>
    make_toolchain(std::string_view name) const {
        if (name == "msvc") {
            auto cfg = argo::toolchain::discover_msvc_config(runner);
            if (!cfg) {
                return std::unexpected(cfg.error());
            }
            return std::make_unique<argo::toolchain::MsvcToolchain>(std::move(*cfg));
        }
        if (name == "clang-cl") {
            auto cfg = argo::toolchain::discover_clang_cl_config(runner);
            if (!cfg) {
                return std::unexpected(cfg.error());
            }
            return std::make_unique<argo::toolchain::ClangClToolchain>(std::move(*cfg));
        }
        if (name == "gcc") {
            auto cfg = argo::toolchain::discover_gcc_config();
            if (!cfg) {
                return std::unexpected(cfg.error());
            }
            return std::make_unique<argo::toolchain::GccToolchain>(std::move(*cfg));
        }
        if (name == "clang") {
            auto cfg = argo::toolchain::discover_clang_config();
            if (!cfg) {
                return std::unexpected(cfg.error());
            }
            return std::make_unique<argo::toolchain::ClangToolchain>(std::move(*cfg));
        }
        if (name.empty()) {
#ifdef _WIN32
            // Windows auto-detection priority: msvc -> clang -> clang-cl
            auto msvc_cfg = argo::toolchain::discover_msvc_config(runner);
            if (msvc_cfg) {
                return std::make_unique<argo::toolchain::MsvcToolchain>(std::move(*msvc_cfg));
            }
            auto clang_cfg = argo::toolchain::discover_clang_config();
            if (clang_cfg) {
                return std::make_unique<argo::toolchain::ClangToolchain>(std::move(*clang_cfg));
            }
            auto cl_cfg = argo::toolchain::discover_clang_cl_config(runner);
            if (cl_cfg) {
                return std::make_unique<argo::toolchain::ClangClToolchain>(std::move(*cl_cfg));
            }
            return std::unexpected(std::format(
                "no usable Windows C++23 toolchain found (tried msvc, clang, clang-cl):\n"
                "  msvc:     {}\n"
                "  clang:    {}\n"
                "  clang-cl: {}",
                msvc_cfg.error(), clang_cfg.error(), cl_cfg.error()));
#else
            auto cfg = argo::toolchain::discover_clang_config();
            if (!cfg) {
                return std::unexpected(cfg.error());
            }
            return std::make_unique<argo::toolchain::ClangToolchain>(std::move(*cfg));
#endif
        }
        return std::unexpected(std::format(
            "unsupported toolchain '{}' (expected 'msvc', 'clang', 'clang-cl', or 'gcc')", name));
    }

    [[nodiscard]] Result<std::unique_ptr<argo::toolchain::Toolchain>>
    make_clippy_toolchain(const argo::config::GlobalConfig& cfg) const {
        const bool explicit_tc = global.toolchain.has_value() || !cfg.toolchain.empty();
#ifdef _WIN32
        if (!explicit_tc) {
            auto cl_cfg = argo::toolchain::discover_clang_cl_config(runner);
            if (cl_cfg) {
                reporter.status(
                    "Note",
                    "auto-selected 'clang-cl' toolchain for clang-tidy compatibility "
                    "(override with --toolchain)");
                return std::make_unique<argo::toolchain::ClangClToolchain>(std::move(*cl_cfg));
            }
            auto clang_cfg = argo::toolchain::discover_clang_config();
            if (clang_cfg) {
                reporter.status(
                    "Note",
                    "auto-selected 'clang' toolchain for clang-tidy compatibility "
                    "(override with --toolchain)");
                return std::make_unique<argo::toolchain::ClangToolchain>(std::move(*clang_cfg));
            }
            auto msvc_cfg = argo::toolchain::discover_msvc_config(runner);
            if (msvc_cfg) {
                return std::make_unique<argo::toolchain::MsvcToolchain>(std::move(*msvc_cfg));
            }
            return std::unexpected(std::format(
                "no usable Windows C++23 toolchain found for clippy (tried clang-cl, clang, "
                "msvc):\n"
                "  clang-cl: {}\n"
                "  clang:    {}\n"
                "  msvc:     {}",
                cl_cfg.error(), clang_cfg.error(), msvc_cfg.error()));
        }
#else
        (void)explicit_tc;
#endif
        return make_toolchain(effective_toolchain_name(cfg));
    }

    [[nodiscard]] Result<void> sync_workspace_lockfile(const argo::build::LoadedWorkspace& ws,
                                                       const argo::config::GlobalConfig& cfg,
                                                       bool include_dev = false) const {
        if (!ws.is_workspace) {
            return {};
        }
        std::vector<std::filesystem::path> roots;
        roots.reserve(ws.members.size());
        for (const auto& m : ws.members) {
            roots.push_back(m.root_dir);
        }
        argo::resolver::ResolveOptions ropts;
        ropts.include_dev = include_dev;
        ropts.include_build = false;
        ropts.locked = global.locked;
        ropts.frozen = global.frozen;
        ropts.offline = global.offline;
        ropts.write_lockfile = !global.locked && !global.frozen;
        ropts.lockfile_dir = ws.root_dir;
        ropts.global_config = cfg;
        ropts.feature_selection = argo::features::FeatureSelection{
            .requested_features = global.features,
            .all_features = global.all_features,
            .no_default_features = global.no_default_features,
        };
        if (auto r = argo::resolver::resolve_multi_root_dependencies(roots, ropts, runner); !r) {
            return std::unexpected(r.error());
        }
        return {};
    }

    [[nodiscard]] argo::build::BuildExecOptions
    make_exec_options(const argo::build::LoadedWorkspace& ws, const argo::config::GlobalConfig& cfg,
                      std::string_view tc_name) const {
        argo::build::BuildExecOptions exec;
        exec.locked = ws.is_workspace ? false : global.locked;
        exec.frozen = ws.is_workspace ? false : global.frozen;
        exec.offline = global.offline || global.frozen;
        exec.lockfile_dir = ws.root_dir;
        exec.global_config = cfg;
        exec.target_triple = effective_target();
        exec.wrapper = effective_wrapper(cfg);
        if (ws.is_workspace) {
            exec.target_root_override = ws.root_dir / "target";
            exec.write_lockfile = false;
        }
        exec.toolchain_name = std::string(tc_name);
        exec.feature_selection = argo::features::FeatureSelection{
            .requested_features = global.features,
            .all_features = global.all_features,
            .no_default_features = global.no_default_features,
        };
        exec.cas_override = global.cas;
        exec.pgo_generate = global.pgo_generate;
        if (global.pgo_use) {
            exec.pgo_use = *global.pgo_use;
        }
        return exec;
    }

    [[nodiscard]] Result<std::pair<std::string, std::string>>
    resolve_registry_url(const std::optional<std::string>& cli_reg,
                         const argo::config::GlobalConfig& cfg,
                         const argo::manifest::Manifest* manifest = nullptr) const {
        std::map<std::string, std::string, std::less<>> regs = cfg.registries;
        if (manifest != nullptr) {
            for (const auto& [k, v] : manifest->registries) {
                regs.insert_or_assign(k, v);
            }
        }
        std::string name = cli_reg.value_or(cfg.default_registry);
        if (name.empty() && regs.size() == 1) {
            name = regs.begin()->first;
        }
        const auto it = regs.find(name);
        if (it == regs.end()) {
            return std::unexpected(std::format(
                "registry '{}' is not configured (define [registries.{}] in ~/.argo/config.toml "
                "or Argo.toml)",
                name, name.empty() ? "default" : name));
        }
        return std::pair<std::string, std::string>{it->first, it->second};
    }

    void sync_workspace_compdb_if_present(const argo::build::LoadedWorkspace& ws,
                                          const argo::config::GlobalConfig& cfg,
                                          const argo::toolchain::Toolchain& tc,
                                          std::string_view tc_name,
                                          argo::toolchain::BuildProfile profile,
                                          std::size_t jobs) const {
        if (!ws.is_workspace) {
            return;
        }
        const auto compdb_path = ws.root_dir / "compile_commands.json";
        const auto ex = argo::fs::exists(compdb_path);
        if (!ex || !*ex) {
            return;
        }
        std::vector<std::filesystem::path> member_dirs;
        member_dirs.reserve(ws.members.size());
        for (const auto& m : ws.members) {
            member_dirs.push_back(m.root_dir);
        }
        auto exec = make_exec_options(ws, cfg, tc_name);
        exec.sync_compdb = false;
        if (auto r = argo::build::generate_workspace_compdb(
                member_dirs, profile, compdb_path, tc, runner, jobs, exec, /*ensure_bmis=*/false,
                /*only_if_changed=*/true);
            !r) {
            reporter.warning(std::format("compile_commands.json sync skipped: {}", r.error()));
        }
    }

    // Best-effort helper to generate or refresh `compile_commands.json` for LSP/clangd.
    void sync_compdb_best_effort(const std::filesystem::path& project_dir,
                                 argo::toolchain::BuildProfile profile,
                                 std::optional<std::size_t> cli_jobs, bool require_existing) const {
        const auto ws = argo::build::load_workspace(project_dir);
        if (!ws) {
            return;
        }
        const auto compdb_path =
            (ws->is_workspace ? ws->root_dir : project_dir) / "compile_commands.json";
        if (require_existing) {
            const auto ex = argo::fs::exists(compdb_path);
            if (!ex || !*ex) {
                return;
            }
        }
        const auto cfg = load_config(ws->root_dir);
        if (!cfg) {
            return;
        }
        const auto tc = make_toolchain(effective_toolchain_name(*cfg));
        if (!tc) {
            reporter.warning(std::format("compile_commands.json skipped: {}", tc.error()));
            return;
        }
        const std::string tc_name((*tc)->toolchain_id());
        const std::size_t jobs = effective_jobs(cli_jobs, *cfg);
        const auto exec = make_exec_options(*ws, *cfg, tc_name);
        if (ws->is_workspace) {
            std::vector<std::filesystem::path> member_dirs;
            member_dirs.reserve(ws->members.size());
            for (const auto& m : ws->members) {
                member_dirs.push_back(m.root_dir);
            }
            const auto res = argo::build::generate_workspace_compdb(
                member_dirs, profile, compdb_path, **tc, runner, jobs, exec, /*ensure_bmis=*/true,
                /*only_if_changed=*/require_existing);
            if (!res) {
                reporter.warning(std::format("compile_commands.json skipped: {}", res.error()));
                return;
            }
            reporter.status("Generated", res->string());
            return;
        }
        const auto res = argo::build::generate_compdb(project_dir, profile, compdb_path, **tc,
                                                      runner, jobs, exec);
        if (!res) {
            reporter.warning(std::format("compile_commands.json skipped: {}", res.error()));
            return;
        }
        reporter.status("Generated", res->string());
    }

    void finish_scaffold_setup(const std::filesystem::path& target_dir, argo::cmd::VcsKind vcs,
                               argo::build::ide::IdeKind ide, bool no_compdb) const {
        const auto git_res = argo::cmd::init_git_repo(target_dir, vcs, runner);
        switch (git_res.status) {
        case argo::cmd::GitInitStatus::Initialized:
            reporter.status("Initialized", "git repository");
            break;
        case argo::cmd::GitInitStatus::Failed:
            reporter.warning(std::format("git init skipped: {}", git_res.detail));
            break;
        case argo::cmd::GitInitStatus::SkippedExistingRepo:
            reporter.detail("git init skipped: already inside an existing git repository");
            break;
        case argo::cmd::GitInitStatus::SkippedDisabled:
            break;
        }

        const argo::build::ide::IdeSetupOptions ide_opts{
            .ide = ide,
            .force = false,
        };
        const auto ide_res = argo::build::ide::setup_ide_lsp(target_dir, ide_opts, runner);
        if (!ide_res) {
            reporter.warning(std::format("IDE LSP setup skipped: {}", ide_res.error()));
        } else {
            if (ide_res->detected.kind != argo::build::ide::IdeKind::None &&
                !ide_res->written_files.empty()) {
                const std::string clangd_label =
                    ide_res->clangd.found ? ide_res->clangd.resolved_path : "clangd-21";
                reporter.status("Configured",
                                std::format("{} LSP ({})", ide_res->detected.display_name,
                                            clangd_label));
            }
            for (const auto& note : ide_res->notes) {
                if (note.find("differs") != std::string::npos ||
                    note.find("not found") != std::string::npos) {
                    reporter.warning(note);
                } else {
                    reporter.detail(note);
                }
            }
        }

        if (!no_compdb) {
            sync_compdb_best_effort(target_dir, argo::toolchain::BuildProfile::Debug, std::nullopt,
                                    /*require_existing=*/false);
        }
    }

    // -----------------------------------------------------------------------
    // Subcommand handlers
    // -----------------------------------------------------------------------

    [[nodiscard]] Result<int> operator()(const argo::cli::VersionCommand&) const {
        std::println("{}", kArgoVersion);
        return 0;
    }

    [[nodiscard]] Result<int> operator()(const argo::cli::HelpCommand& cmd) const {
        if (cmd.subcommand.has_value()) {
            const auto text = argo::cli::usage_text_for(*cmd.subcommand);
            if (!text) {
                return std::unexpected(text.error());
            }
            std::print("{}", *text);
            return 0;
        }
        std::print("{}", argo::cli::usage_text());
        return 0;
    }

    [[nodiscard]] Result<int> operator()(const argo::cli::NewCommand& cmd) const {
        const argo::cmd::ScaffoldOptions opts{
            .kind = cmd.kind,
            .edition = cmd.edition,
        };
        if (auto res = argo::cmd::new_project(cmd.path, opts); !res) {
            return std::unexpected(res.error());
        }
        reporter.status("Creating", std::format("{} `{}` package", kind_label(cmd.kind),
                                                cmd.path.filename().string()));
        finish_scaffold_setup(cmd.path, cmd.vcs, cmd.ide, cmd.no_compdb);
        return 0;
    }

    [[nodiscard]] Result<int> operator()(const argo::cli::InitCommand& cmd) const {
        const std::filesystem::path target = cmd.path.empty() ? cwd : cmd.path;
        const argo::cmd::ScaffoldOptions opts{
            .kind = cmd.kind,
            .edition = cmd.edition,
        };
        if (auto res = argo::cmd::init_project(target, opts); !res) {
            return std::unexpected(res.error());
        }
        reporter.status("Creating", std::format("{} `{}` package", kind_label(cmd.kind),
                                                target.filename().string()));
        finish_scaffold_setup(target, cmd.vcs, cmd.ide, cmd.no_compdb);
        return 0;
    }

    [[nodiscard]] Result<int> operator()(const argo::cli::CleanCommand& cmd) const {
        if (!cmd.cache && !cmd.std_cache && !cmd.cas) {
            const auto ws_root = argo::build::find_workspace_root(cwd);
            const std::filesystem::path dir = ws_root ? *ws_root : cwd;
            if (auto res = argo::build::clean_project(dir); !res) {
                return std::unexpected(res.error());
            }
            reporter.status("Removing", (dir / "target").string());
            return 0;
        }

        const auto cache_root = resolve_global_cache_root();
        const bool clean_std = cmd.cache || cmd.std_cache;
        const bool clean_cas = cmd.cache || cmd.cas;

        std::vector<std::string_view> subdirs;
        if (clean_std) {
            subdirs.push_back("std");
        }
        if (clean_cas) {
            subdirs.push_back("cas");
        }

        std::size_t total_files = 0;
        std::uintmax_t total_bytes = 0;
        for (const std::string_view sub : subdirs) {
            const auto sub_dir = cache_root / sub;
            const auto is_dir = argo::fs::is_directory(sub_dir);
            if (!is_dir) {
                return std::unexpected(is_dir.error());
            }
            if (!*is_dir) {
                reporter.detail(std::format("{} (already clean)", sub_dir.string()));
                continue;
            }
            std::size_t files = 0;
            std::uintmax_t bytes = 0;
            std::error_code ec;
            for (std::filesystem::recursive_directory_iterator it(sub_dir, ec), end;
                 it != end && !ec; it.increment(ec)) {
                std::error_code entry_ec;
                if (!it->is_regular_file(entry_ec) || entry_ec) {
                    continue;
                }
                const auto sz = it->file_size(entry_ec);
                if (!entry_ec) {
                    ++files;
                    bytes += sz;
                }
            }
            reporter.status("Removing",
                            std::format("{} ({} file(s), {})", sub_dir.string(), files,
                                        argo::build::format_byte_size(bytes)));
            if (auto rm = argo::fs::remove_all(sub_dir); !rm) {
                return std::unexpected(rm.error());
            }
            total_files += files;
            total_bytes += bytes;
        }

        reporter.status("Finished",
                        std::format("removed {} file(s), freed {} from global cache", total_files,
                                    argo::build::format_byte_size(total_bytes)));
        return 0;
    }

    [[nodiscard]] Result<int> operator()(const argo::cli::BuildCommand& cmd) const {
        const auto t0 = std::chrono::steady_clock::now();
        const auto ws = load_ws(cwd);
        if (!ws) {
            return std::unexpected(ws.error());
        }
        const auto members =
            argo::build::select_workspace_members(*ws, cwd, global.packages, global.workspace);
        if (!members) {
            return std::unexpected(members.error());
        }
        const auto cfg = load_config(ws->root_dir);
        if (!cfg) {
            return std::unexpected(cfg.error());
        }
        const auto tc = make_toolchain(effective_toolchain_name(*cfg));
        if (!tc) {
            return std::unexpected(tc.error());
        }
        const std::string tc_name((*tc)->toolchain_id());
        const std::size_t jobs = effective_jobs(cmd.jobs, *cfg);
        const bool want_examples =
            cmd.build_examples || cmd.example_filter.has_value() || cmd.all_targets;
        const bool want_tests = cmd.build_tests || cmd.test_filter.has_value() || cmd.all_targets;
        const bool want_benches =
            cmd.build_benches || cmd.bench_filter.has_value() || cmd.all_targets;
        const bool want_primary = cmd.all_targets || cmd.bins || cmd.bin.has_value() ||
                                  (!want_examples && !want_tests && !want_benches);
        const bool include_dev = want_tests || want_benches;
        if (auto lk = sync_workspace_lockfile(*ws, *cfg, include_dev); !lk) {
            return std::unexpected(lk.error());
        }

        std::optional<argo::build::TimingSink> shared_timings;
        if (cmd.timings) {
            shared_timings.emplace();
        }
        std::size_t total_cas_hits = 0;
        std::size_t total_cas_misses = 0;
        std::size_t total_tests_built = 0;
        std::size_t total_benches_built = 0;

        const bool use_unified_ws_build =
            members->size() > 1 && (want_primary || want_examples);
        if (use_unified_ws_build) {
            std::vector<std::filesystem::path> member_dirs;
            member_dirs.reserve(members->size());
            for (const auto* member : *members) {
                member_dirs.push_back(member->root_dir);
                reporter.status("Compiling", std::format("{} v{} ({})", member->name,
                                                         member->manifest.package.version,
                                                         member->root_dir.string()));
            }
            auto primary_exec = make_exec_options(*ws, *cfg, tc_name);
            primary_exec.emit_timings = cmd.timings;
            if (shared_timings) {
                primary_exec.external_timings_sink = &*shared_timings;
            }
            primary_exec.sync_compdb = false;
            primary_exec.include_binaries = want_primary;
            primary_exec.build_examples = want_examples;
            primary_exec.example_filter = cmd.example_filter.value_or("");

            const auto ws_built = argo::build::build_workspace_members(
                member_dirs, cmd.profile, **tc, runner, jobs, primary_exec);
            if (!ws_built) {
                return std::unexpected(ws_built.error());
            }
            bool found_requested_bin = !cmd.bin.has_value();
            for (const auto& mres : ws_built->members) {
                if (cmd.bin && mres.output.binaries.contains(*cmd.bin)) {
                    found_requested_bin = true;
                }
                if (mres.output.staticlib_path && mres.output.staticlib_rebuilt) {
                    reporter.status("Archiving", mres.output.staticlib_path->string());
                }
                if (mres.output.cdylib_path && mres.output.cdylib_rebuilt) {
                    reporter.status("Linking", mres.output.cdylib_path->string());
                }
            }
            if (!found_requested_bin) {
                return std::unexpected(std::format("no binary target named '{}'", *cmd.bin));
            }
            total_cas_hits += ws_built->cas_hits;
            total_cas_misses += ws_built->cas_misses;
            if (ws_built->cas_hits > 0 || ws_built->cas_misses > 0) {
                reporter.status("CAS", std::format("{} hit(s), {} miss(es)", ws_built->cas_hits,
                                                   ws_built->cas_misses));
            }
        }

        for (const auto* member : *members) {
            auto exec = make_exec_options(*ws, *cfg, tc_name);
            exec.emit_timings = cmd.timings;
            if (shared_timings) {
                exec.external_timings_sink = &*shared_timings;
                exec.timing_id_prefix = member->name + ":";
            }
            exec.sync_compdb = !ws->is_workspace;

            bool announced_member = use_unified_ws_build;
            auto announce_member = [&]() {
                if (!announced_member) {
                    reporter.status("Compiling", std::format("{} v{} ({})", member->name,
                                                             member->manifest.package.version,
                                                             member->root_dir.string()));
                    announced_member = true;
                }
            };

            if (!use_unified_ws_build && (want_primary || want_examples)) {
                auto primary_exec = exec;
                primary_exec.include_binaries = want_primary;
                primary_exec.build_examples = want_examples;
                primary_exec.example_filter = cmd.example_filter.value_or("");

                announce_member();
                const auto built = argo::build::build_project(member->root_dir, cmd.profile, **tc,
                                                              runner, jobs, primary_exec);
                if (!built) {
                    return std::unexpected(built.error());
                }
                if (cmd.bin && !built->binaries.contains(*cmd.bin)) {
                    return std::unexpected(std::format("no binary target named '{}'", *cmd.bin));
                }
                if (built->staticlib_path && built->staticlib_rebuilt) {
                    reporter.status("Archiving", built->staticlib_path->string());
                }
                if (built->cdylib_path && built->cdylib_rebuilt) {
                    reporter.status("Linking", built->cdylib_path->string());
                }
                total_cas_hits += built->cas_hits;
                total_cas_misses += built->cas_misses;
                if (built->cas_hits > 0 || built->cas_misses > 0) {
                    reporter.status("CAS", std::format("{} hit(s), {} miss(es)", built->cas_hits,
                                                       built->cas_misses));
                }
            }

            if (want_tests) {
                announce_member();
                auto test_exec = exec;
                test_exec.include_dev = true;
                if (shared_timings) {
                    test_exec.timing_id_prefix = member->name + ":tests:";
                }
                const auto test_exes = argo::build::build_test_targets(
                    member->root_dir, cmd.profile, cmd.test_filter.value_or(""), **tc, runner, jobs,
                    test_exec);
                if (!test_exes) {
                    return std::unexpected(test_exes.error());
                }
                total_tests_built += test_exes->size();
                if (!test_exes->empty()) {
                    reporter.detail(std::format("built {} test target(s) for {}", test_exes->size(),
                                                member->name));
                }
            }

            if (want_benches) {
                announce_member();
                auto bench_exec = exec;
                bench_exec.include_dev = true;
                if (shared_timings) {
                    bench_exec.timing_id_prefix = member->name + ":benches:";
                }
                const auto bench_exes = argo::build::build_bench_targets(
                    member->root_dir, cmd.profile, cmd.bench_filter.value_or(""), **tc, runner,
                    jobs, bench_exec);
                if (!bench_exes) {
                    return std::unexpected(bench_exes.error());
                }
                total_benches_built += bench_exes->size();
                if (!bench_exes->empty()) {
                    reporter.detail(std::format("built {} bench target(s) for {}",
                                                bench_exes->size(), member->name));
                }
            }
        }
        if (cmd.test_filter && total_tests_built == 0) {
            return std::unexpected(std::format("no test target matching '{}'", *cmd.test_filter));
        }
        if (cmd.bench_filter && total_benches_built == 0) {
            return std::unexpected(
                std::format("no bench target matching '{}'", *cmd.bench_filter));
        }
        if (shared_timings) {
            const argo::build::TimingMetadata meta{
                .profile = std::string(argo::build::profile_dir_name(cmd.profile)),
                .toolchain = tc_name,
                .jobs = jobs,
                .generated_at = {},
                .cas_hits = total_cas_hits,
                .cas_misses = total_cas_misses,
            };
            const auto written = argo::build::write_timings_artifacts(
                ws->root_dir / "target" / "argo-timings", shared_timings->snapshot(), meta);
            if (!written) {
                return std::unexpected(written.error());
            }
            reporter.status("Timings", written->html_path.string());
        }
        sync_workspace_compdb_if_present(*ws, *cfg, **tc, tc_name, cmd.profile, jobs);

        const double elapsed =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        reporter.finished(argo::build::profile_dir_name(cmd.profile), profile_summary(cmd.profile),
                          elapsed);
        return 0;
    }

    [[nodiscard]] Result<int> operator()(const argo::cli::RunCommand& cmd) const {
        const auto ws = load_ws(cwd);
        if (!ws) {
            return std::unexpected(ws.error());
        }
        const auto members =
            argo::build::select_workspace_members(*ws, cwd, global.packages, global.workspace);
        if (!members) {
            return std::unexpected(members.error());
        }
        if (members->size() != 1) {
            return std::unexpected(
                "multiple workspace members matched; specify one package with '-p <pkg>'");
        }
        const auto cfg = load_config(ws->root_dir);
        if (!cfg) {
            return std::unexpected(cfg.error());
        }
        const auto tc = make_toolchain(effective_toolchain_name(*cfg));
        if (!tc) {
            return std::unexpected(tc.error());
        }
        const std::string tc_name((*tc)->toolchain_id());
        const std::size_t jobs = effective_jobs(cmd.jobs, *cfg);
        if (auto lk = sync_workspace_lockfile(*ws, *cfg); !lk) {
            return std::unexpected(lk.error());
        }
        auto exec = make_exec_options(*ws, *cfg, tc_name);
        exec.sync_compdb = !ws->is_workspace;
        const auto* member = (*members)[0];

        if (cmd.example) {
            reporter.status("Running", std::format("example `{}`", *cmd.example));
            auto rc = argo::build::run_example(member->root_dir, cmd.profile, *cmd.example,
                                               cmd.program_args, **tc, runner, jobs, exec);
            sync_workspace_compdb_if_present(*ws, *cfg, **tc, tc_name, cmd.profile, jobs);
            return rc;
        }
        reporter.status("Running", member->name);
        auto rc = argo::build::run_project(member->root_dir, cmd.profile, cmd.program_args, **tc,
                                           runner, jobs, cmd.bin.value_or(""), exec);
        sync_workspace_compdb_if_present(*ws, *cfg, **tc, tc_name, cmd.profile, jobs);
        return rc;
    }

    [[nodiscard]] Result<int> operator()(const argo::cli::CheckCommand& cmd) const {
        const auto t0 = std::chrono::steady_clock::now();
        const auto ws = load_ws(cwd);
        if (!ws) {
            return std::unexpected(ws.error());
        }
        const auto members =
            argo::build::select_workspace_members(*ws, cwd, global.packages, global.workspace);
        if (!members) {
            return std::unexpected(members.error());
        }
        const auto cfg = load_config(ws->root_dir);
        if (!cfg) {
            return std::unexpected(cfg.error());
        }
        const auto tc = make_toolchain(effective_toolchain_name(*cfg));
        if (!tc) {
            return std::unexpected(tc.error());
        }
        const std::string tc_name((*tc)->toolchain_id());
        const std::size_t jobs = effective_jobs(cmd.jobs, *cfg);
        if (auto lk = sync_workspace_lockfile(*ws, *cfg); !lk) {
            return std::unexpected(lk.error());
        }
        auto exec = make_exec_options(*ws, *cfg, tc_name);
        exec.sync_compdb = !ws->is_workspace;

        for (const auto* member : *members) {
            reporter.status("Checking",
                            std::format("{} v{}", member->name, member->manifest.package.version));
            if (auto r = argo::build::check_project(member->root_dir, cmd.profile, **tc, runner,
                                                    jobs, exec);
                !r) {
                return std::unexpected(r.error());
            }
        }
        sync_workspace_compdb_if_present(*ws, *cfg, **tc, tc_name, cmd.profile, jobs);
        const double elapsed =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        reporter.finished(argo::build::profile_dir_name(cmd.profile), profile_summary(cmd.profile),
                          elapsed);
        return 0;
    }

    [[nodiscard]] Result<int> operator()(const argo::cli::TestCommand& cmd) const {
        const auto ws = load_ws(cwd);
        if (!ws) {
            return std::unexpected(ws.error());
        }
        const auto members =
            argo::build::select_workspace_members(*ws, cwd, global.packages, global.workspace);
        if (!members) {
            return std::unexpected(members.error());
        }
        const auto cfg = load_config(ws->root_dir);
        if (!cfg) {
            return std::unexpected(cfg.error());
        }
        const auto tc = make_toolchain(effective_toolchain_name(*cfg));
        if (!tc) {
            return std::unexpected(tc.error());
        }
        const std::string tc_name((*tc)->toolchain_id());
        const std::size_t jobs = effective_jobs(cmd.jobs, *cfg);
        if (auto lk = sync_workspace_lockfile(*ws, *cfg, /*include_dev=*/true); !lk) {
            return std::unexpected(lk.error());
        }
        auto exec = make_exec_options(*ws, *cfg, tc_name);
        exec.sync_compdb = !ws->is_workspace;

        int total_passed = 0;
        int total_failed = 0;
        for (const auto* member : *members) {
            const auto summary = argo::build::test_project(member->root_dir, cmd.profile,
                                                           cmd.filter, **tc, runner, jobs, exec,
                                                           cmd.test_args);
            if (!summary) {
                return std::unexpected(summary.error());
            }
            for (const auto& tc_res : summary->results) {
                if (tc_res.passed) {
                    std::println("     Running test `{}` ... ok", tc_res.name);
                } else {
                    std::println("     Running test `{}` ... FAILED (exit code {})", tc_res.name,
                                 tc_res.exit_code);
                }
            }
            total_passed += summary->passed;
            total_failed += summary->failed;
        }
        sync_workspace_compdb_if_present(*ws, *cfg, **tc, tc_name, cmd.profile, jobs);
        std::println("test result: {}. {} passed; {} failed", total_failed == 0 ? "ok" : "FAILED",
                     total_passed, total_failed);
        return total_failed == 0 ? 0 : 1;
    }

    [[nodiscard]] Result<int> operator()(const argo::cli::BenchCommand& cmd) const {
        const auto ws = load_ws(cwd);
        if (!ws) {
            return std::unexpected(ws.error());
        }
        const auto members =
            argo::build::select_workspace_members(*ws, cwd, global.packages, global.workspace);
        if (!members) {
            return std::unexpected(members.error());
        }
        const auto cfg = load_config(ws->root_dir);
        if (!cfg) {
            return std::unexpected(cfg.error());
        }
        const auto tc = make_toolchain(effective_toolchain_name(*cfg));
        if (!tc) {
            return std::unexpected(tc.error());
        }
        const std::string tc_name((*tc)->toolchain_id());
        const std::size_t jobs = effective_jobs(cmd.jobs, *cfg);
        if (auto lk = sync_workspace_lockfile(*ws, *cfg, /*include_dev=*/true); !lk) {
            return std::unexpected(lk.error());
        }
        auto exec = make_exec_options(*ws, *cfg, tc_name);
        exec.sync_compdb = !ws->is_workspace;
        const argo::build::BenchOptions bopts{
            .pin_cpus = cmd.pin_cpus,
            .repeat = cmd.repeat,
        };

        const bool json_mode = (cmd.format == "json");
        int total_passed = 0;
        int total_failed = 0;
        std::vector<argo::build::BenchBaselineEntry> baseline_entries;
        std::string effective_lto;
        for (const auto* member : *members) {
            if (effective_lto.empty() && !member->manifest.release_profile.lto.empty()) {
                effective_lto = member->manifest.release_profile.lto;
            }
            reporter.status("Benchmarking", member->name);
            const auto summary = argo::build::bench_project(
                member->root_dir, cmd.filter, cmd.bench_args, **tc, runner, jobs, exec, bopts);
            if (!summary) {
                return std::unexpected(summary.error());
            }
            for (const auto& br : summary->results) {
                if (!json_mode) {
                    if (cmd.repeat > 1 && br.run_seconds.size() > 1) {
                        std::println(
                            "     Bench `{}` ... {} (median {:.3f}s; min {:.3f}s, max {:.3f}s, "
                            "N={})",
                            br.name, br.passed ? "ok" : "FAILED", br.median_seconds, br.min_seconds,
                            br.max_seconds, br.run_seconds.size());
                    } else {
                        std::println("     Bench `{}` ... {} ({:.3f}s)", br.name,
                                     br.passed ? "ok" : "FAILED", br.elapsed_seconds);
                    }
                }
                baseline_entries.push_back(argo::build::BenchBaselineEntry{
                    .package = member->name,
                    .name = br.name,
                    .median_seconds = br.median_seconds,
                    .min_seconds = br.min_seconds,
                    .max_seconds = br.max_seconds,
                    .repeat = br.run_seconds.empty() ? cmd.repeat : br.run_seconds.size(),
                });
            }
            total_passed += summary->passed;
            total_failed += summary->failed;
        }
        sync_workspace_compdb_if_present(*ws, *cfg, **tc, tc_name,
                                         argo::toolchain::BuildProfile::Release, jobs);
        if (!json_mode) {
            std::println("bench result: {}. {} passed; {} failed",
                         total_failed == 0 ? "ok" : "FAILED", total_passed, total_failed);
        }

        if (effective_lto.empty()) {
            effective_lto = "off";
        }
        std::string pgo_mode = "none";
        if (global.pgo_generate) {
            pgo_mode = "generate";
        } else if (global.pgo_use) {
            pgo_mode = "use:" + global.pgo_use->string();
        }
        const auto provenance = argo::build::collect_bench_provenance(
            cmd.pin_cpus.value_or(""), tc_name, effective_lto, pgo_mode, "release");
        const auto baseline_dir = ws->root_dir / "target" / "argo-bench";

        bool regression_failed = false;
        if (cmd.save_baseline && total_failed == 0) {
            const argo::build::BenchBaseline current{
                .name = *cmd.save_baseline,
                .provenance = provenance,
                .entries = baseline_entries,
            };
            const auto saved_path = argo::build::save_bench_baseline(baseline_dir, current);
            if (!saved_path) {
                return std::unexpected(saved_path.error());
            }
            reporter.status("Saved", std::format("baseline {} -> {}", *cmd.save_baseline,
                                                 saved_path->string()));
        }

        if (cmd.baseline) {
            const auto saved = argo::build::load_bench_baseline(baseline_dir, *cmd.baseline);
            if (!saved) {
                return std::unexpected(saved.error());
            }
            const argo::build::BenchBaseline current{
                .name = "current",
                .provenance = provenance,
                .entries = baseline_entries,
            };
            const double threshold = cmd.fail_on_regression_pct.value_or(5.0);
            const auto report = argo::build::compare_bench_baseline(*saved, current, threshold);
            if (json_mode) {
                std::print("{}", argo::build::format_bench_comparison_json(report));
            } else {
                std::print("{}", argo::build::format_bench_comparison_text(report));
            }
            if (cmd.fail_on_regression_pct.has_value() && report.regressions > 0) {
                regression_failed = true;
            }
        } else if (json_mode) {
            argo::json::JsonValue::Object root;
            root.emplace("schema_version", argo::json::JsonValue{1});
            root.emplace("passed", argo::json::JsonValue{static_cast<std::int64_t>(total_passed)});
            root.emplace("failed", argo::json::JsonValue{static_cast<std::int64_t>(total_failed)});
            argo::json::JsonValue::Object prov;
            prov.emplace("cpu_model", argo::json::JsonValue{provenance.cpu_model});
            prov.emplace("pin_cpus", argo::json::JsonValue{provenance.pin_cpus});
            prov.emplace("compiler", argo::json::JsonValue{provenance.compiler});
            prov.emplace("lto", argo::json::JsonValue{provenance.lto});
            prov.emplace("pgo", argo::json::JsonValue{provenance.pgo});
            prov.emplace("profile", argo::json::JsonValue{provenance.profile});
            prov.emplace("timestamp", argo::json::JsonValue{provenance.timestamp});
            root.emplace("provenance", argo::json::JsonValue{std::move(prov)});
            argo::json::JsonValue::Array arr;
            arr.reserve(baseline_entries.size());
            for (const auto& e : baseline_entries) {
                argo::json::JsonValue::Object item;
                item.emplace("package", argo::json::JsonValue{e.package});
                item.emplace("name", argo::json::JsonValue{e.name});
                item.emplace("median_seconds", argo::json::JsonValue{e.median_seconds});
                item.emplace("min_seconds", argo::json::JsonValue{e.min_seconds});
                item.emplace("max_seconds", argo::json::JsonValue{e.max_seconds});
                item.emplace("repeat", argo::json::JsonValue{static_cast<std::int64_t>(e.repeat)});
                arr.emplace_back(std::move(item));
            }
            root.emplace("entries", argo::json::JsonValue{std::move(arr)});
            std::println("{}", argo::json::serialize_json(argo::json::JsonValue{std::move(root)},
                                                          /*pretty=*/true));
        }

        return (total_failed == 0 && !regression_failed) ? 0 : 1;
    }

    [[nodiscard]] Result<int> operator()(const argo::cli::CompdbCommand& cmd) const {
        const auto ws = load_ws(cwd);
        if (!ws) {
            return std::unexpected(ws.error());
        }
        const auto members =
            argo::build::select_workspace_members(*ws, cwd, global.packages, global.workspace);
        if (!members) {
            return std::unexpected(members.error());
        }
        const auto cfg = load_config(ws->root_dir);
        if (!cfg) {
            return std::unexpected(cfg.error());
        }
        const auto tc = make_toolchain(effective_toolchain_name(*cfg));
        if (!tc) {
            return std::unexpected(tc.error());
        }
        const std::string tc_name((*tc)->toolchain_id());
        const std::size_t jobs = effective_jobs(cmd.jobs, *cfg);
        if (auto lk = sync_workspace_lockfile(*ws, *cfg); !lk) {
            return std::unexpected(lk.error());
        }
        auto exec = make_exec_options(*ws, *cfg, tc_name);
        exec.sync_compdb = false;
        if (ws->is_workspace) {
            std::vector<std::filesystem::path> member_dirs;
            if (!global.packages.empty()) {
                member_dirs.reserve(members->size());
                for (const auto* m : *members) {
                    member_dirs.push_back(m->root_dir);
                }
            } else {
                member_dirs.reserve(ws->members.size());
                for (const auto& m : ws->members) {
                    member_dirs.push_back(m.root_dir);
                }
            }
            const auto out_path = ws->root_dir / "compile_commands.json";
            const auto res = argo::build::generate_workspace_compdb(
                member_dirs, cmd.profile, out_path, **tc, runner, jobs, exec,
                /*ensure_bmis=*/true, /*only_if_changed=*/false);
            if (!res) {
                return std::unexpected(res.error());
            }
            reporter.status("Generated", res->string());
            return 0;
        }

        const auto* member = (*members)[0];
        const auto out_path = member->root_dir / "compile_commands.json";
        const auto res = argo::build::generate_compdb(member->root_dir, cmd.profile, out_path, **tc,
                                                      runner, jobs, exec);
        if (!res) {
            return std::unexpected(res.error());
        }
        reporter.status("Generated", res->string());
        return 0;
    }

    [[nodiscard]] Result<int> operator()(const argo::cli::FmtCommand& cmd) const {
        const auto ws = argo::build::load_workspace(cwd);
        if (!ws) {
            return std::unexpected(ws.error());
        }
        const auto members =
            argo::build::select_workspace_members(*ws, cwd, global.packages, global.workspace);
        if (!members) {
            return std::unexpected(members.error());
        }

        argo::build::FmtOptions opts;
        opts.check = cmd.check;
        opts.extra_args = cmd.extra_args;

        bool all_ok = true;
        for (const auto* member : *members) {
            const auto res = argo::build::format_project(member->root_dir, opts, runner);
            if (!res) {
                return std::unexpected(res.error());
            }
            if (!res->output.empty()) {
                std::print(std::cerr, "{}", res->output);
            }
            if (!res->ok) {
                all_ok = false;
            } else {
                reporter.status(cmd.check ? "Checking" : "Formatting",
                                std::format("{} ({} file(s))", member->name, res->file_count));
            }
        }
        return all_ok ? 0 : 1;
    }

    [[nodiscard]] Result<int> operator()(const argo::cli::ClippyCommand& cmd) const {
        const auto ws = load_ws(cwd);
        if (!ws) {
            return std::unexpected(ws.error());
        }
        const auto members =
            argo::build::select_workspace_members(*ws, cwd, global.packages, global.workspace);
        if (!members) {
            return std::unexpected(members.error());
        }
        const auto cfg = load_config(ws->root_dir);
        if (!cfg) {
            return std::unexpected(cfg.error());
        }
        const auto tc = make_clippy_toolchain(*cfg);
        if (!tc) {
            return std::unexpected(tc.error());
        }
        const std::string tc_name((*tc)->toolchain_id());
        const std::size_t jobs = effective_jobs(cmd.jobs, *cfg);
        if (auto lk = sync_workspace_lockfile(*ws, *cfg, /*include_dev=*/cmd.all_targets); !lk) {
            return std::unexpected(lk.error());
        }
        auto exec = make_exec_options(*ws, *cfg, tc_name);
        if (cmd.all_targets) {
            exec.include_dev = true;
        }

        std::size_t total_failed = 0;
        bool emitted_msvc_module_warn = false;
        for (const auto* member : *members) {
            auto files = argo::build::collect_clippy_files(member->root_dir, cmd.all_targets);
            if (!files) {
                return std::unexpected(files.error());
            }
            if (cmd.all_targets) {
                auto add_explicit = [&](const std::vector<argo::manifest::TargetSpec>& specs) {
                    for (const auto& sp : specs) {
                        const auto p = sp.path.is_relative() ? (member->root_dir / sp.path) : sp.path;
                        if (const auto ex = argo::fs::exists(p); ex && *ex) {
                            files->push_back(p);
                        }
                    }
                };
                add_explicit(member->manifest.bins);
                add_explicit(member->manifest.benches);
                add_explicit(member->manifest.examples);
                std::ranges::sort(*files);
                const auto dup = std::ranges::unique(*files);
                files->erase(dup.begin(), dup.end());
            }
            if (tc_name == "msvc" && !emitted_msvc_module_warn &&
                member_uses_cxx_modules(member->manifest, *files)) {
                reporter.warning(
                    "clang-tidy cannot consume MSVC .ifc BMIs for C++20/23 modules (such as "
                    "`import std;`); pass `--toolchain clang-cl` or `--toolchain clang` for full "
                    "module-aware static analysis");
                emitted_msvc_module_warn = true;
            }
            const auto compdb_dir =
                argo::build::compute_profile_dir(member->root_dir, cmd.profile, exec, tc_name);
            const auto compdb_file = compdb_dir / "compile_commands.json";
            if (auto r = argo::build::generate_compdb(member->root_dir, cmd.profile, compdb_file,
                                                      **tc, runner, jobs, exec);
                !r) {
                return std::unexpected(r.error());
            }
            reporter.status("Checking", std::format("{} ({} unit(s) via clang-tidy)", member->name,
                                                    files->size()));
            std::string checks_override =
                argo::manifest::clippy_preset_checks(member->manifest.lints.clippy_preset);
            for (const auto& chk : member->manifest.lints.clippy_checks) {
                if (chk.empty()) {
                    continue;
                }
                if (!checks_override.empty()) {
                    checks_override += ",";
                }
                checks_override += chk;
            }
            argo::build::ClippyOptions copts{
                .fix = cmd.fix,
                .quiet = true,
                .deny_warnings = cmd.deny_warnings,
                .tidy_override = {},
                .checks_override = std::move(checks_override),
                .extra_args = cmd.extra_args,
                .jobs = jobs,
            };
            const auto summary =
                argo::build::run_clippy_on_files(compdb_dir, *files, copts, runner);
            if (!summary) {
                return std::unexpected(summary.error());
            }
            for (const auto& r : summary->results) {
                if (!r.output.empty()) {
                    std::print(std::cerr, "{}", r.output);
                }
            }
            total_failed += summary->failed;
        }
        return total_failed == 0 ? 0 : 1;
    }

    [[nodiscard]] Result<int> operator()(const argo::cli::TreeCommand& cmd) const {
        const auto ws = argo::build::load_workspace(cwd);
        if (!ws) {
            return std::unexpected(ws.error());
        }
        const auto members =
            argo::build::select_workspace_members(*ws, cwd, global.packages, global.workspace);
        if (!members) {
            return std::unexpected(members.error());
        }
        const auto cfg = load_config(ws->root_dir);
        if (!cfg) {
            return std::unexpected(cfg.error());
        }

        const argo::build::TreeOptions topts{
            .max_depth = cmd.max_depth,
            .modules = cmd.modules,
        };

        for (const auto* member : *members) {
            argo::resolver::ResolveOptions ropts;
            ropts.include_dev = cmd.dev;
            ropts.include_build = cmd.build;
            ropts.locked = global.locked;
            ropts.frozen = global.frozen;
            ropts.offline = global.offline;
            ropts.write_lockfile = false;
            ropts.lockfile_dir = ws->root_dir;
            ropts.global_config = *cfg;

            auto resolved =
                argo::resolver::resolve_project_dependencies(member->root_dir, ropts, runner);
            if (!resolved) {
                return std::unexpected(resolved.error());
            }
            std::vector<argo::build::ResolvedPackage> pkg_graph;
            pkg_graph.reserve(resolved->packages.size());
            for (auto& p : resolved->packages) {
                pkg_graph.push_back(
                    argo::build::ResolvedPackage{std::move(p.name), std::move(p.root_dir),
                                                 std::move(p.manifest), std::move(p.dep_names)});
            }

            if (cmd.modules) {
                auto plans = argo::build::plan_all_packages(pkg_graph);
                if (!plans) {
                    return std::unexpected(plans.error());
                }
                std::print("{}", argo::build::render_module_tree(pkg_graph, *plans, topts));
            } else {
                std::print("{}", argo::build::render_package_tree(pkg_graph, topts));
            }
        }
        return 0;
    }

    [[nodiscard]] Result<int> operator()(const argo::cli::AddCommand& cmd) const {
        const auto ws = argo::build::load_workspace(cwd);
        if (!ws) {
            return std::unexpected(ws.error());
        }
        const auto members =
            argo::build::select_workspace_members(*ws, cwd, global.packages, global.workspace);
        if (!members) {
            return std::unexpected(members.error());
        }
        if (members->size() != 1) {
            return std::unexpected(
                "multiple workspace members matched; specify one package with '-p <pkg>'");
        }
        const auto* member = (*members)[0];
        const auto cfg = load_config(ws->root_dir);
        if (!cfg) {
            return std::unexpected(cfg.error());
        }

        argo::build::AddDepRequest req{
            .spec = cmd.spec,
            .path = cmd.path,
            .git = cmd.git,
            .tag = cmd.tag,
            .branch = cmd.branch,
            .rev = cmd.rev,
            .registry = cmd.registry,
            .rename = cmd.rename,
            .dev = cmd.dev,
            .build = cmd.build,
            .dry_run = cmd.dry_run,
            .xrepo = cmd.xrepo,
            .pkg_config = cmd.pkg_config,
            .include_dirs = cmd.include_dirs,
            .sources = cmd.sources,
            .defines = cmd.defines,
            .flags = cmd.flags,
            .links = cmd.links,
            .link_dirs = cmd.link_dirs,
            .link_flags = cmd.link_flags,
            .rpath = cmd.rpath,
        };

        // Bare-name resolution waterfall (when no explicit `--path`/`--git`/`--xrepo`/`--pkg-config`
        // and not a URL / `gh:` / `owner/repo` / `xrepo:` / `sys:` shorthand):
        //   1. Configured Argo Registry (if `--registry` specified or registry is configured & has pkg)
        //   2. Built-in / user `~/.argo/aliases.toml` catalog + dynamic `git ls-remote --tags`
        //   3. System `pkg-config` (`--exists <name>`)
        //   4. Installed `xrepo` fallback
        std::string default_reg_ver;
        const bool is_bare_name_add = !cmd.path && !cmd.git && !cmd.xrepo && !cmd.pkg_config &&
                                      !argo::build::is_non_registry_add_spec(cmd.spec);
        if (is_bare_name_add) {
            const auto at_pos = cmd.spec.find('@');
            const std::string bare_name =
                (at_pos == std::string::npos) ? cmd.spec : cmd.spec.substr(0, at_pos);
            const std::string bare_ver_req =
                (at_pos == std::string::npos) ? std::string{} : cmd.spec.substr(at_pos + 1);

            bool resolved_via_registry = false;
            const auto reg = resolve_registry_url(cmd.registry, *cfg, &member->manifest);
            if (reg) {
                if (!bare_ver_req.empty()) {
                    resolved_via_registry = true;
                } else {
                    const auto cache_root = argo::git_source::resolve_cache_root();
                    const auto index_dir = argo::registry::sync_registry_index(
                        reg->second, cache_root, global.offline, runner);
                    if (!index_dir) {
                        if (cmd.registry.has_value()) {
                            return std::unexpected(index_dir.error());
                        }
                    } else if (const auto records =
                                   argo::registry::lookup_registry_package(*index_dir, bare_name);
                               records) {
                        std::optional<argo::semver::Version> best;
                        for (const auto& rec : *records) {
                            if (rec.yanked) {
                                continue;
                            }
                            if (const auto v = argo::semver::parse_version(rec.vers)) {
                                if (!best || *v > *best) {
                                    best = *v;
                                }
                            }
                        }
                        if (best) {
                            default_reg_ver = "^" + argo::semver::to_string(*best);
                            resolved_via_registry = true;
                        }
                    }
                }
            } else if (cmd.registry.has_value()) {
                return std::unexpected(reg.error());
            }

            if (!resolved_via_registry && !cmd.registry.has_value()) {
                auto catalog = argo::build::load_effective_catalog(ws->root_dir);
                if (!catalog) {
                    return std::unexpected(catalog.error());
                }
                if (const auto entry = argo::build::lookup_catalog_entry(*catalog, bare_name)) {
                    req.spec = bare_name;
                    req.git = entry->git_url;
                    if (req.include_dirs.empty()) {
                        req.include_dirs = entry->include_dirs;
                    }
                    if (req.sources.empty()) {
                        req.sources = entry->sources;
                    }
                    if (req.defines.empty()) {
                        req.defines = entry->defines;
                    }
                    if (req.flags.empty()) {
                        req.flags = entry->flags;
                    }
                    if (req.links.empty()) {
                        req.links = entry->links;
                    }
                    if (req.link_dirs.empty()) {
                        req.link_dirs = entry->link_dirs;
                    }
                    if (req.link_flags.empty()) {
                        req.link_flags = entry->link_flags;
                    }
                    req.rpath = req.rpath || entry->rpath;

                    if (!req.tag && !req.branch && !req.rev && !global.offline) {
                        const auto latest = argo::build::resolve_latest_git_tag(
                            entry->git_url, bare_ver_req, runner);
                        if (!latest) {
                            return std::unexpected(latest.error());
                        }
                        if (latest->has_value()) {
                            req.tag = (*latest)->tag;
                            reporter.status(
                                "Resolving",
                                std::format("{} -> {} @ {}", bare_name, entry->git_url,
                                            (*latest)->tag));
                        } else if (!bare_ver_req.empty()) {
                            return std::unexpected(std::format(
                                "no git tag matching '{}' found in '{}'", bare_ver_req,
                                entry->git_url));
                        } else {
                            reporter.status(
                                "Resolving",
                                std::format("{} -> {} (default branch)", bare_name,
                                            entry->git_url));
                        }
                    } else if (!bare_ver_req.empty() && global.offline) {
                        return std::unexpected(std::format(
                            "cannot resolve version '{}' for '{}' while --offline", bare_ver_req,
                            bare_name));
                    }
                } else if (bare_ver_req.empty()) {
                    // Fallback 3: probe system `pkg-config --exists <name>`.
                    argo::process::CommandSpec pc_probe;
                    pc_probe.args = {"pkg-config", "--exists", bare_name};
                    pc_probe.capture_output = true;
                    if (const auto pc_res = runner.run(pc_probe);
                        pc_res && pc_res->exit_code == 0) {
                        req.pkg_config = true;
                        reporter.status("Resolving",
                                        std::format("{} via system pkg-config", bare_name));
                    } else {
                        // Fallback 4: probe `xrepo --version`.
                        argo::process::CommandSpec xr_probe;
                        xr_probe.args = {"xrepo", "--version"};
                        xr_probe.capture_output = true;
                        if (const auto xr_res = runner.run(xr_probe);
                            xr_res && xr_res->exit_code == 0) {
                            req.xrepo = true;
                            reporter.status("Resolving", std::format("{} via xrepo", bare_name));
                        } else {
                            return std::unexpected(std::format(
                                "package '{}' not found in built-in catalog, system pkg-config, "
                                "or configured registries\n"
                                "  hint: run `argo search {}` or add via:\n"
                                "    argo add <owner>/<repo> [--tag <tag>]\n"
                                "    argo add --git <url> [--include-dir <dir>]\n"
                                "    argo add --xrepo {}\n"
                                "    or register it in ~/.argo/aliases.toml",
                                bare_name, bare_name, bare_name));
                        }
                    }
                } else if (!reg) {
                    return std::unexpected(std::format(
                        "package '{}' not found in built-in catalog and no registry is configured\n"
                        "  hint: use `argo add <owner>/<repo> --tag <tag>` or configure "
                        "[registries.default] in ~/.argo/config.toml",
                        bare_name));
                }
            }
        }

        const auto manifest_path = member->root_dir / "Argo.toml";
        const auto original_manifest =
            cmd.dry_run ? std::optional<std::string>{}
                        : argo::fs::read_text_file(manifest_path).value_or(std::string{});
        auto rollback_manifest = [&]() {
            if (!cmd.dry_run && original_manifest && !original_manifest->empty()) {
                (void)argo::fs::write_text_file_atomic(manifest_path, *original_manifest);
            }
            argo::git_source::cleanup_stale_git_temps();
        };

        const auto added =
            argo::build::add_dependency_to_manifest(member->root_dir, req, default_reg_ver);
        if (!added) {
            return std::unexpected(added.error());
        }
        if (added->is_xrepo) {
            reporter.status("Adding", std::format("{} to [build].xrepo{}", added->dep_key,
                                                  cmd.dry_run ? " (dry-run)" : ""));
        } else if (added->is_pkg_config) {
            reporter.status("Adding", std::format("{} to [build].pkg_config{}", added->dep_key,
                                                  cmd.dry_run ? " (dry-run)" : ""));
        } else {
            reporter.status("Adding",
                            std::format("{} = {} to [{}]{}", added->dep_key, added->formatted_value,
                                        added->section, cmd.dry_run ? " (dry-run)" : ""));
        }

        if (!cmd.dry_run) {
            ScopedSigIntGuard sigint_guard;
            auto fail_or_interrupt = [&](std::string err) -> Result<int> {
                rollback_manifest();
                if (sigint_guard.interrupted()) {
                    return std::unexpected("interrupted; rolled back Argo.toml");
                }
                return std::unexpected(std::move(err));
            };
            if (added->is_xrepo) {
                const auto tc = make_toolchain(effective_toolchain_name(*cfg));
                if (!tc) {
                    return fail_or_interrupt(tc.error());
                }
                const std::string tc_name((*tc)->toolchain_id());
                argo::build::XrepoOptions xopts{
                    .toolchain = tc_name,
                    .stdlib = std::string((*tc)->stdlib_name()),
                    .mode = "debug",
                    .configs_override = {},
                    .auto_install = !global.offline,
                    .offline = global.offline,
                    .xrepo_bin = "xrepo",
                };
                const std::array<std::string, 1> xpkgs{added->dep_key};
                reporter.status("Fetching", std::format("xrepo package `{}`", added->dep_key));
                if (auto xr = argo::build::resolve_xrepo_packages(xpkgs, xopts, runner); !xr) {
                    return fail_or_interrupt(xr.error());
                }
            } else if (added->is_pkg_config) {
                const std::array<std::string, 1> pcpkgs{added->dep_key};
                std::vector<std::string> pc_paths;
                for (const auto& p : member->manifest.build.pkg_config_paths) {
                    std::filesystem::path fp(p);
                    pc_paths.push_back(fp.is_relative()
                                           ? (member->root_dir / fp).lexically_normal().string()
                                           : p);
                }
                if (auto pc = argo::build::resolve_pkg_config(pcpkgs, runner, pc_paths); !pc) {
                    return fail_or_interrupt(pc.error());
                }
            } else {
                argo::resolver::ResolveOptions ropts;
                ropts.include_dev = true;
                ropts.include_build = true;
                ropts.locked = global.locked;
                ropts.frozen = global.frozen;
                ropts.offline = global.offline;
                ropts.write_lockfile = true;
                ropts.lockfile_dir = ws->root_dir;
                ropts.global_config = *cfg;
                if (auto r = argo::resolver::resolve_project_dependencies(member->root_dir, ropts,
                                                                          runner);
                    !r) {
                    return fail_or_interrupt(r.error());
                }
            }
            if (sigint_guard.interrupted()) {
                return fail_or_interrupt("interrupted");
            }
            sync_compdb_best_effort(member->root_dir, argo::toolchain::BuildProfile::Debug,
                                    std::nullopt, /*require_existing=*/true);
        }
        return 0;
    }

    [[nodiscard]] Result<int> operator()(const argo::cli::RemoveCommand& cmd) const {
        const auto ws = argo::build::load_workspace(cwd);
        if (!ws) {
            return std::unexpected(ws.error());
        }
        const auto members =
            argo::build::select_workspace_members(*ws, cwd, global.packages, global.workspace);
        if (!members) {
            return std::unexpected(members.error());
        }
        if (members->size() != 1) {
            return std::unexpected(
                "multiple workspace members matched; specify one package with '-p <pkg>'");
        }
        const auto* member = (*members)[0];
        const auto removed = argo::build::remove_dependencies_from_manifest(
            member->root_dir, cmd.names, cmd.dev, cmd.build, cmd.dry_run, cmd.xrepo,
            cmd.pkg_config);
        if (!removed) {
            return std::unexpected(removed.error());
        }
        for (const auto& name : *removed) {
            reporter.status("Removing", std::format("{}{}", name, cmd.dry_run ? " (dry-run)" : ""));
        }
        if (!cmd.dry_run) {
            if (!cmd.xrepo && !cmd.pkg_config) {
                const auto cfg = load_config(ws->root_dir);
                if (!cfg) {
                    return std::unexpected(cfg.error());
                }
                argo::resolver::ResolveOptions ropts;
                ropts.include_dev = true;
                ropts.include_build = true;
                ropts.locked = global.locked;
                ropts.frozen = global.frozen;
                ropts.offline = global.offline;
                ropts.write_lockfile = true;
                ropts.lockfile_dir = ws->root_dir;
                ropts.global_config = *cfg;
                if (auto r = argo::resolver::resolve_project_dependencies(member->root_dir, ropts,
                                                                          runner);
                    !r) {
                    return std::unexpected(r.error());
                }
            }
            sync_compdb_best_effort(member->root_dir, argo::toolchain::BuildProfile::Debug,
                                    std::nullopt, /*require_existing=*/true);
        }
        return 0;
    }

    [[nodiscard]] Result<int> operator()(const argo::cli::UpdateCommand& cmd) const {
        if (global.locked || global.frozen) {
            return std::unexpected("cannot run 'argo update' with '--locked' or '--frozen'");
        }
        const auto ws = argo::build::load_workspace(cwd);
        if (!ws) {
            return std::unexpected(ws.error());
        }
        const auto cfg = load_config(ws->root_dir);
        if (!cfg) {
            return std::unexpected(cfg.error());
        }

        argo::resolver::ResolveOptions ropts;
        ropts.include_dev = true;
        ropts.include_build = true;
        ropts.offline = global.offline;
        ropts.write_lockfile = !cmd.dry_run;
        ropts.force_update = true;
        if (!global.packages.empty()) {
            ropts.update_package = global.packages.front();
        }
        ropts.precise_version = cmd.precise;
        ropts.lockfile_dir = ws->root_dir;
        ropts.global_config = *cfg;

        std::vector<std::filesystem::path> roots;
        roots.reserve(ws->members.size());
        for (const auto& m : ws->members) {
            roots.push_back(m.root_dir);
        }
        reporter.status("Updating", "dependencies and Argo.lock");
        const auto resolved = argo::resolver::resolve_multi_root_dependencies(roots, ropts, runner);
        if (!resolved) {
            return std::unexpected(resolved.error());
        }
        reporter.status("Locking",
                        std::format("{} package(s){}", resolved->lockfile.packages.size(),
                                    cmd.dry_run ? " (dry-run)" : ""));
        if (!cmd.dry_run) {
            for (const auto& m : ws->members) {
                sync_compdb_best_effort(m.root_dir, argo::toolchain::BuildProfile::Debug,
                                        std::nullopt, /*require_existing=*/true);
            }
        }
        return 0;
    }

    [[nodiscard]] Result<int> operator()(const argo::cli::InstallCommand& cmd) const {
        const auto install_root = resolve_install_root(cmd.root);
        if (!install_root) {
            return std::unexpected(install_root.error());
        }
        if (cmd.list) {
            const auto listed = argo::build::list_installed_packages(*install_root);
            if (!listed) {
                return std::unexpected(listed.error());
            }
            for (const auto& pkg : listed->installs) {
                std::println("{} v{} ({}):", pkg.name, pkg.version, pkg.source);
                for (const auto& bin : pkg.bins) {
                    std::println("    {}", bin);
                }
            }
            return 0;
        }

        const auto cfg = load_config(cwd);
        if (!cfg) {
            return std::unexpected(cfg.error());
        }
        const auto tc = make_toolchain(effective_toolchain_name(*cfg));
        if (!tc) {
            return std::unexpected(tc.error());
        }
        const std::string tc_name((*tc)->toolchain_id());
        const std::size_t jobs = effective_jobs(cmd.jobs, *cfg);

        std::optional<std::filesystem::path> install_path = cmd.path;
        if (!cmd.git && !cmd.package_spec && !global.packages.empty()) {
            const auto base_dir = install_path.value_or(cwd);
            const auto ws = argo::build::load_workspace(base_dir);
            if (!ws) {
                return std::unexpected(ws.error());
            }
            const auto members =
                argo::build::select_workspace_members(*ws, base_dir, global.packages, false);
            if (!members) {
                return std::unexpected(members.error());
            }
            if (members->size() != 1) {
                return std::unexpected(
                    "specify a single workspace package with '-p <pkg>' for 'install'");
            }
            install_path = (*members)[0]->root_dir;
        }

        argo::build::InstallRequest req{
            .package_spec = cmd.package_spec,
            .path = install_path,
            .git = cmd.git,
            .tag = cmd.tag,
            .branch = cmd.branch,
            .rev = cmd.rev,
            .registry = cmd.registry,
            .install_root = *install_root,
            .bin_name = cmd.bin.value_or(""),
            .force = cmd.force,
            .offline = global.offline,
            .global_config = *cfg,
            .cache_root = {},
        };
        const auto installed = argo::build::install_project_ext(cwd, req, **tc, runner, jobs);
        if (!installed) {
            return std::unexpected(installed.error());
        }
        for (const auto& p : *installed) {
            reporter.status("Installing", p.string());
        }
        return 0;
    }

    [[nodiscard]] Result<int> operator()(const argo::cli::UninstallCommand& cmd) const {
        const auto install_root = resolve_install_root(cmd.root);
        if (!install_root) {
            return std::unexpected(install_root.error());
        }
        const auto removed = argo::build::uninstall_packages(*install_root, cmd.packages);
        if (!removed) {
            return std::unexpected(removed.error());
        }
        for (const auto& bin : *removed) {
            reporter.status("Uninstalling", (*install_root / "bin" / bin).string());
        }
        return 0;
    }

    [[nodiscard]] Result<int> operator()(const argo::cli::PublishCommand& cmd) const {
        const auto ws = argo::build::load_workspace(cwd);
        if (!ws) {
            return std::unexpected(ws.error());
        }
        const auto members =
            argo::build::select_workspace_members(*ws, cwd, global.packages, global.workspace);
        if (!members) {
            return std::unexpected(members.error());
        }
        if (members->size() != 1) {
            return std::unexpected(
                "multiple workspace members matched; specify one package with '-p <pkg>'");
        }
        const auto* member = (*members)[0];

        if (!cmd.allow_dirty) {
            argo::process::CommandSpec git_status;
            git_status.args = {"git", "status", "--porcelain"};
            git_status.working_dir = member->root_dir;
            git_status.capture_output = true;
            if (const auto r = runner.run(git_status);
                r && r->exit_code == 0 && !r->output.empty()) {
                return std::unexpected(
                    "working tree has uncommitted changes (commit first or pass '--allow-dirty')");
            }
        }

        const auto cfg = load_config(ws->root_dir);
        if (!cfg) {
            return std::unexpected(cfg.error());
        }
        if (!cmd.no_verify) {
            const auto tc = make_toolchain(effective_toolchain_name(*cfg));
            if (!tc) {
                return std::unexpected(tc.error());
            }
            const std::string tc_name((*tc)->toolchain_id());
            const auto exec = make_exec_options(*ws, *cfg, tc_name);
            reporter.status("Verifying", member->name);
            if (auto r = argo::build::check_project(
                    member->root_dir, argo::toolchain::BuildProfile::Debug, **tc, runner,
                    effective_jobs(std::nullopt, *cfg), exec);
                !r) {
                return std::unexpected(r.error());
            }
        }

        const auto reg = resolve_registry_url(cmd.registry, *cfg, &member->manifest);
        if (!reg) {
            return std::unexpected(reg.error());
        }

        // Resolve local index directory (support direct path or file:// URL).
        const std::filesystem::path index_dir = argo::registry::file_url_to_path(reg->second);

        argo::registry::RegistryVersionRecord meta;
        meta.name = member->manifest.package.name;
        meta.vers = member->manifest.package.version;
        meta.description = member->manifest.package.description;
        meta.license = member->manifest.package.license;
        meta.source_kind = argo::registry::RegistrySourceKind::Tarball;
        for (const auto& dep : member->manifest.dependencies) {
            if (dep.kind == argo::manifest::DependencyKind::Registry) {
                meta.deps.push_back(argo::registry::RegistryDep{
                    .name = dep.name,
                    .req = dep.version_req,
                    .kind = "normal",
                    .package = dep.package_name,
                });
            }
        }

        reporter.status("Packaging", std::format("{} v{}", meta.name, meta.vers));
        const auto published = argo::registry::publish_to_registry(member->root_dir, meta,
                                                                   index_dir, cmd.dry_run, runner);
        if (!published) {
            return std::unexpected(published.error());
        }
        reporter.status("Uploading",
                        std::format("{} v{} to '{}' (sha256:{}{})", published->name,
                                    published->vers, reg->first, published->cksum.substr(0, 12),
                                    cmd.dry_run ? ", dry-run" : ""));
        return 0;
    }

    [[nodiscard]] Result<int> operator()(const argo::cli::SearchCommand& cmd) const {
        const auto cfg = load_config(cwd);
        if (!cfg) {
            return std::unexpected(cfg.error());
        }
        const auto manifest = argo::manifest::load_manifest(cwd);
        const auto reg = resolve_registry_url(cmd.registry, *cfg, manifest ? &*manifest : nullptr);
        if (!reg) {
            if (cmd.registry.has_value()) {
                return std::unexpected(reg.error());
            }
            const auto ws_root = argo::build::find_workspace_root(cwd);
            const auto catalog =
                argo::build::load_effective_catalog(ws_root ? *ws_root : cwd);
            if (!catalog) {
                return std::unexpected(catalog.error());
            }
            const auto hits = argo::build::search_catalog(*catalog, cmd.query, cmd.limit);
            if (hits.empty()) {
                std::println("No matches for '{}' in built-in/user catalog.", cmd.query);
                return 0;
            }
            for (const auto& hit : hits) {
                std::string alias_note;
                if (!hit.aliases.empty()) {
                    alias_note = " [aliases: ";
                    for (std::size_t i = 0; i < hit.aliases.size(); ++i) {
                        if (i > 0) {
                            alias_note += ", ";
                        }
                        alias_note += hit.aliases[i];
                    }
                    alias_note += "]";
                }
                std::println("{}{} — {} ({})", hit.name, alias_note, hit.description, hit.git_url);
            }
            return 0;
        }
        const auto cache_root = argo::git_source::resolve_cache_root();
        const auto index_dir =
            argo::registry::sync_registry_index(reg->second, cache_root, global.offline, runner);
        if (!index_dir) {
            return std::unexpected(index_dir.error());
        }
        const auto hits = argo::registry::search_registry(*index_dir, cmd.query, cmd.limit);
        if (!hits) {
            return std::unexpected(hits.error());
        }
        for (const auto& hit : *hits) {
            if (hit.description.empty()) {
                std::println("{} = \"{}\"", hit.name, hit.latest_version);
            } else {
                std::println("{} = \"{}\" # {}", hit.name, hit.latest_version, hit.description);
            }
        }
        return 0;
    }

    [[nodiscard]] Result<int> operator()(const argo::cli::YankCommand& cmd) const {
        const auto cfg = load_config(cwd);
        if (!cfg) {
            return std::unexpected(cfg.error());
        }
        const auto manifest = argo::manifest::load_manifest(cwd);
        const auto reg = resolve_registry_url(cmd.registry, *cfg, manifest ? &*manifest : nullptr);
        if (!reg) {
            return std::unexpected(reg.error());
        }
        const std::filesystem::path index_dir = argo::registry::file_url_to_path(reg->second);
        if (auto r = argo::registry::yank_in_registry(index_dir, cmd.package, cmd.version, cmd.undo,
                                                      runner);
            !r) {
            return std::unexpected(r.error());
        }
        reporter.status(cmd.undo ? "Unyanking" : "Yanking",
                        std::format("{} v{}", cmd.package, cmd.version));
        return 0;
    }

    [[nodiscard]] Result<int> operator()(const argo::cli::DenyCommand& cmd) const {
        const auto ws = argo::build::load_workspace(cwd);
        if (!ws) {
            return std::unexpected(ws.error());
        }
        const auto cfg = load_config(ws->root_dir);
        if (!cfg) {
            return std::unexpected(cfg.error());
        }
        const auto deny_cfg = argo::build::load_deny_config(ws->root_dir);
        if (!deny_cfg) {
            return std::unexpected(deny_cfg.error());
        }
        const auto advisories = argo::build::load_advisories(deny_cfg->advisories.db_paths);
        if (!advisories) {
            return std::unexpected(advisories.error());
        }

        std::vector<std::filesystem::path> roots;
        roots.reserve(ws->members.size());
        for (const auto& m : ws->members) {
            roots.push_back(m.root_dir);
        }
        argo::resolver::ResolveOptions ropts;
        ropts.include_dev = true;
        ropts.include_build = true;
        ropts.locked = global.locked;
        ropts.frozen = global.frozen;
        ropts.offline = global.offline;
        ropts.write_lockfile = false;
        ropts.lockfile_dir = ws->root_dir;
        ropts.global_config = *cfg;

        const auto resolved = argo::resolver::resolve_multi_root_dependencies(roots, ropts, runner);
        if (!resolved) {
            return std::unexpected(resolved.error());
        }

        std::vector<argo::build::DenyPackageInfo> pkgs;
        pkgs.reserve(resolved->packages.size());
        for (const auto& p : resolved->packages) {
            pkgs.push_back(argo::build::DenyPackageInfo{
                .name = p.name,
                .version = p.version,
                .license = p.license,
                .source = p.source,
                .yanked = p.yanked,
            });
        }

        const auto report =
            argo::build::run_deny_check(*deny_cfg, pkgs, *advisories, cmd.categories);
        for (const auto& f : report.findings) {
            const std::string msg = std::format("[{}] {}", f.category, f.message);
            if (f.level == argo::build::LintLevel::Deny) {
                reporter.error(msg);
            } else if (f.level == argo::build::LintLevel::Warn) {
                reporter.warning(msg);
            }
        }
        reporter.status("Finished", std::format("deny check ({} error(s), {} warning(s))",
                                                report.errors, report.warnings));
        return report.errors == 0 ? 0 : 1;
    }

    [[nodiscard]] Result<int> operator()(const argo::cli::IrimCommand& cmd) const {
        const auto ws_root = argo::build::find_workspace_root(cwd);
        if (!ws_root) {
            return std::unexpected(ws_root.error());
        }
        const auto cfg = load_config(*ws_root);
        if (!cfg) {
            return std::unexpected(cfg.error());
        }
        const auto tc = make_toolchain(effective_toolchain_name(*cfg));
        if (!tc) {
            return std::unexpected(tc.error());
        }
        const std::string_view active_tc_id = (*tc)->toolchain_id();
        const std::string tc_name(active_tc_id);
        const auto target_ctx = argo::manifest::host_target_context(active_tc_id);
        const auto ws = argo::build::load_workspace(cwd, target_ctx);
        if (!ws) {
            return std::unexpected(ws.error());
        }
        emit_workspace_warnings(*ws);
        const auto members =
            argo::build::select_workspace_members(*ws, cwd, global.packages, global.workspace);
        if (!members) {
            return std::unexpected(members.error());
        }
        const std::size_t jobs = effective_jobs(cmd.jobs, *cfg);

        const auto mode = cmd.asan_only   ? argo::build::IrimMode::StrictAsanUbsan
                          : cmd.tsan_only ? argo::build::IrimMode::Tsan
                                          : argo::build::IrimMode::Both;

#ifdef _WIN32
        constexpr bool kIsWindows = true;
#else
        constexpr bool kIsWindows = false;
#endif
        for (const auto& note : argo::build::irim_skip_notes(mode, active_tc_id, kIsWindows)) {
            reporter.warning(note);
        }
        if (kIsWindows && mode == argo::build::IrimMode::Tsan) {
            return std::unexpected(
                "ThreadSanitizer (TSan) is not supported on Windows; run `argo irim --asan-only` "
                "or omit `--tsan-only` to run the supported Windows sanitizer pass");
        }

#ifdef _WIN32
        if (active_tc_id == "msvc" && !members->empty()) {
            const auto first_base = argo::build::resolve_compile_options(
                members->front()->manifest, argo::toolchain::BuildProfile::Debug,
                members->front()->root_dir, active_tc_id, (*tc)->uses_msvc_flags());
            const auto first_passes =
                argo::build::build_irim_passes(first_base, mode, active_tc_id, kIsWindows);
            if (!first_passes.empty()) {
                const auto vs_env = argo::toolchain::discover_vs_env(runner);
                if (!vs_env) {
                    return std::unexpected(vs_env.error());
                }
                if (auto asan_rt = argo::build::check_msvc_asan_runtime(*vs_env); !asan_rt) {
                    return std::unexpected(asan_rt.error());
                }
            }
        }
#endif

        int total_passed = 0;
        int total_failed = 0;
        for (const auto* member : *members) {
            const auto base_opts = argo::build::resolve_compile_options(
                member->manifest, argo::toolchain::BuildProfile::Debug, member->root_dir,
                active_tc_id, (*tc)->uses_msvc_flags());
            const auto passes =
                argo::build::build_irim_passes(base_opts, mode, active_tc_id, kIsWindows);
            if (passes.empty()) {
                return std::unexpected(std::format(
                    "no supported irim sanitizer passes available for toolchain '{}' on this "
                    "platform",
                    active_tc_id));
            }

            for (const auto& pass : passes) {
                reporter.status("Checking", std::format("{} [irim: {}]", member->name, pass.name));
                auto exec = make_exec_options(*ws, *cfg, tc_name);
                exec.profile_subdir_override = pass.target_subdir;
                exec.compile_opts_override = pass.opts;
                exec.env_overrides =
                    std::map<std::string, std::string>(pass.env.begin(), pass.env.end());

                const auto summary = argo::build::test_project(
                    member->root_dir, argo::toolchain::BuildProfile::Debug, cmd.filter, **tc,
                    runner, jobs, exec);
                if (!summary) {
                    return std::unexpected(summary.error());
                }
                for (const auto& r : summary->results) {
                    std::println("     [{}] `{}` ... {}", pass.name, r.name,
                                 r.passed ? "ok" : "FAILED");
                }
                total_passed += summary->passed;
                total_failed += summary->failed;
            }
        }
        std::println("irim result: {}. {} passed; {} failed", total_failed == 0 ? "ok" : "FAILED",
                     total_passed, total_failed);
        return total_failed == 0 ? 0 : 1;
    }

    [[nodiscard]] Result<int> operator()(const argo::cli::DoctorCommand&) const {
        const auto report = argo::build::run_doctor(runner);
        const bool use_ansi = argo::ui::should_use_color(global.color);
        std::print("{}", argo::build::format_doctor_report(report, use_ansi));
        return report.is_healthy() ? 0 : 1;
    }

    [[nodiscard]] Result<int> operator()(const argo::cli::IdeCommand& cmd) const {
        const auto ws = argo::build::load_workspace(cwd);
        std::filesystem::path target_dir = cwd;
        if (ws) {
            if (ws->is_workspace && global.packages.empty()) {
                target_dir = ws->root_dir;
            } else {
                const auto members = argo::build::select_workspace_members(*ws, cwd, global.packages,
                                                                           global.workspace);
                if (!members) {
                    return std::unexpected(members.error());
                }
                target_dir = (*members)[0]->root_dir;
            }
        }

        if (cmd.detect_only) {
            const auto detected = argo::build::ide::detect_ide(target_dir);
            const auto clangd = argo::build::ide::discover_clangd(runner);
            const auto has_clangd_cfg = argo::fs::exists(target_dir / ".clangd");
            const auto has_compdb = argo::fs::exists(target_dir / "compile_commands.json");

            std::println("IDE:      {} ({})", detected.display_name,
                         detected.evidence.empty() ? "none" : detected.evidence);
            if (clangd.found) {
                std::println("clangd:   {} ({}{})", clangd.resolved_path, clangd.version_line,
                             clangd.version_matches ? "" : " [VERSION MISMATCH]");
            } else {
                std::println("clangd:   not found");
            }
            std::println(".clangd:  {}", (has_clangd_cfg && *has_clangd_cfg) ? "present" : "missing");
            std::println("compdb:   {}",
                         (has_compdb && *has_compdb) ? "present" : "missing");
            return 0;
        }

        const argo::build::ide::IdeSetupOptions opts{
            .ide = cmd.ide,
            .force = cmd.force,
        };
        const auto report = argo::build::ide::setup_ide_lsp(target_dir, opts, runner);
        if (!report) {
            return std::unexpected(report.error());
        }

#ifdef _WIN32
        const std::string clangd_label =
            report->clangd.found ? report->clangd.resolved_path : "clangd (not found)";
#else
        const std::string clangd_label =
            report->clangd.found ? report->clangd.resolved_path : "clangd-21 (not found)";
#endif
        reporter.status("Detected", std::format("{} (clangd: {})", report->detected.display_name,
                                                clangd_label));
        for (const auto& p : report->written_files) {
            reporter.status("Writing", p.string());
        }
        for (const auto& p : report->preserved_files) {
            reporter.status("Preserving", std::format("{} (pass '--force' to overwrite)",
                                                      p.string()));
        }
        for (const auto& note : report->notes) {
            if (note.find("differs") != std::string::npos ||
                note.find("not found") != std::string::npos) {
                reporter.warning(note);
            } else {
                reporter.status("Note", note);
            }
        }

        if (!cmd.no_compdb && ws) {
            const auto cfg = load_config(ws->root_dir);
            if (!cfg) {
                return std::unexpected(cfg.error());
            }
            const auto tc = make_toolchain(effective_toolchain_name(*cfg));
            if (!tc) {
                return std::unexpected(tc.error());
            }
            const std::string tc_name((*tc)->toolchain_id());
            const std::size_t jobs = effective_jobs(cmd.jobs, *cfg);
            if (auto lk = sync_workspace_lockfile(*ws, *cfg); !lk) {
                return std::unexpected(lk.error());
            }
            const auto exec = make_exec_options(*ws, *cfg, tc_name);
            const auto out_path = target_dir / "compile_commands.json";
            if (ws->is_workspace && global.packages.empty()) {
                std::vector<std::filesystem::path> member_dirs;
                member_dirs.reserve(ws->members.size());
                for (const auto& m : ws->members) {
                    member_dirs.push_back(m.root_dir);
                }
                const auto res = argo::build::generate_workspace_compdb(
                    member_dirs, cmd.profile, out_path, **tc, runner, jobs, exec,
                    /*ensure_bmis=*/true, /*only_if_changed=*/false);
                if (!res) {
                    return std::unexpected(res.error());
                }
                reporter.status("Generated", res->string());
            } else {
                const auto res = argo::build::generate_compdb(target_dir, cmd.profile, out_path,
                                                              **tc, runner, jobs, exec);
                if (!res) {
                    return std::unexpected(res.error());
                }
                reporter.status("Generated", res->string());
            }
            if (tc_name == "msvc") {
                reporter.status(
                    "Note",
                    "MSVC .ifc BMIs are skipped for clangd; run `argo ide --toolchain clang` for "
                    "full C++23 module navigation");
            }
        }
        return 0;
    }

    [[nodiscard]] Result<int> operator()(const argo::cli::FixCommand& cmd) const {
        const auto ws = argo::build::load_workspace(cwd);
        if (!ws) {
            return std::unexpected(ws.error());
        }
        const auto members =
            argo::build::select_workspace_members(*ws, cwd, global.packages, global.workspace);
        if (!members) {
            return std::unexpected(members.error());
        }
        const auto cfg = load_config(ws->root_dir);
        if (!cfg) {
            return std::unexpected(cfg.error());
        }
        const auto tc = make_toolchain(effective_toolchain_name(*cfg));
        if (!tc) {
            return std::unexpected(tc.error());
        }
        const std::string tc_name((*tc)->toolchain_id());
        const std::size_t jobs = effective_jobs(cmd.jobs, *cfg);
        const auto exec = make_exec_options(*ws, *cfg, tc_name);

        for (const auto* member : *members) {
            const auto compdb_dir = argo::build::compute_profile_dir(
                member->root_dir, argo::toolchain::BuildProfile::Debug, exec, tc_name);
            const auto compdb_file = compdb_dir / "compile_commands.json";
            if (auto r = argo::build::generate_compdb(member->root_dir,
                                                      argo::toolchain::BuildProfile::Debug,
                                                      compdb_file, **tc, runner, jobs, exec);
                !r) {
                return std::unexpected(r.error());
            }

            argo::build::FixOptions fopts;
            fopts.allow_dirty = cmd.allow_dirty;
            fopts.dry_run = cmd.dry_run;
            fopts.jobs = jobs;
            fopts.compdb_dir = compdb_dir;
            fopts.tidy_extra_args = cmd.extra_args;
            if (!cmd.dry_run) {
                const auto member_root = member->root_dir;
                const argo::toolchain::Toolchain* tc_ptr = tc->get();
                argo::process::ProcessRunner* runner_ptr = &runner;
                fopts.verify_fn = [member_root, tc_ptr, runner_ptr, jobs, exec]() {
                    return argo::build::check_project(member_root,
                                                      argo::toolchain::BuildProfile::Debug, *tc_ptr,
                                                      *runner_ptr, jobs, exec);
                };
            }

            reporter.status("Fixing",
                            std::format("{}{}", member->name, cmd.dry_run ? " (dry-run)" : ""));
            const auto res = argo::build::run_fix(member->root_dir, fopts, runner);
            if (!res) {
                return std::unexpected(res.error());
            }
            for (const auto& cr : res->clippy.results) {
                if (!cr.output.empty()) {
                    std::print(std::cerr, "{}", cr.output);
                }
            }
            reporter.status("Fixed",
                            std::format("{} ({} file(s) checked, {} modified)", member->name,
                                        res->files_checked, res->files_modified));
        }
        return 0;
    }

    [[nodiscard]] Result<int> operator()(const argo::cli::WatchCommand& cmd) const {
        const auto ws = argo::build::load_workspace(cwd);
        if (!ws) {
            return std::unexpected(ws.error());
        }

        const auto run_action = [this, &cmd]() -> Result<int> {
            if (cmd.subaction == "check") {
                return (*this)(argo::cli::CheckCommand{cmd.profile, cmd.jobs});
            }
            if (cmd.subaction == "test") {
                return (*this)(argo::cli::TestCommand{cmd.profile, cmd.jobs, {}, {}});
            }
            if (cmd.subaction == "build") {
                argo::cli::BuildCommand bc;
                bc.profile = cmd.profile;
                bc.jobs = cmd.jobs;
                return (*this)(bc);
            }
            if (cmd.subaction == "clippy") {
                return (*this)(argo::cli::ClippyCommand{cmd.profile, cmd.jobs, false, false, false, {}});
            }
            return (*this)(argo::cli::FmtCommand{true, {}});
        };

        reporter.status("Watching", std::format("{} (-x {}, debounce {}ms)", ws->root_dir.string(),
                                                cmd.subaction, cmd.debounce_ms));
        auto first = run_action();
        if (cmd.once) {
            return first;
        }
        if (!first) {
            reporter.error(first.error());
        }

        const std::array<std::filesystem::path, 1> roots{ws->root_dir};
        argo::watch::WatchOptions wopts;
        wopts.debounce_ms = static_cast<std::uint32_t>(cmd.debounce_ms);
        ScopedSigIntGuard sigint_guard;
        auto watcher = argo::watch::NativeFileWatcher::create(roots, wopts);
        if (!watcher) {
            return std::unexpected(watcher.error());
        }
        ScopedActiveWatcher watcher_guard(&*watcher);

        while (!sigint_guard.interrupted()) {
            auto batch = watcher->wait_for_batch();
            if (!batch) {
                return std::unexpected(batch.error());
            }
            if (batch->empty() || sigint_guard.interrupted()) {
                return 0;
            }
            reporter.status(
                "Changed", std::format("{} path(s) -> running `{}`", batch->size(), cmd.subaction));
            if (auto r = run_action(); !r) {
                reporter.error(r.error());
            }
        }
        return 0;
    }

    [[nodiscard]] Result<int> operator()(const argo::cli::CompletionsCommand& cmd) const {
        const auto kind = argo::cli::parse_shell_kind(cmd.shell);
        if (!kind) {
            return std::unexpected(kind.error());
        }
        std::print("{}", argo::cli::generate_completions(*kind));
        return 0;
    }

    [[nodiscard]] Result<int> operator()(const argo::cli::DocCommand& cmd) const {
        const auto ws = argo::build::load_workspace(cwd);
        if (!ws) {
            return std::unexpected(ws.error());
        }
        const auto members =
            argo::build::select_workspace_members(*ws, cwd, global.packages, global.workspace);
        if (!members) {
            return std::unexpected(members.error());
        }

        constexpr std::array<std::string_view, 1> kModExt{".cppm"};
        std::vector<argo::build::doc::PackageDocInput> pkg_docs;
        pkg_docs.reserve(members->size());
        for (const auto* member : *members) {
            auto files = argo::fs::list_files_recursive(member->root_dir / "src", kModExt);
            if (!files) {
                return std::unexpected(files.error());
            }
            argo::build::doc::PackageDocInput pdoc;
            pdoc.package_name = member->manifest.package.name;
            pdoc.version = member->manifest.package.version;
            pdoc.description = member->manifest.package.description;
            for (const auto& f : *files) {
                auto extracted = argo::build::doc::extract_module_docs_from_file(f, ws->root_dir);
                if (!extracted) {
                    return std::unexpected(extracted.error());
                }
                if (!extracted->module_name.empty()) {
                    pdoc.modules.push_back(std::move(*extracted));
                }
            }
            pkg_docs.push_back(std::move(pdoc));
        }

        const std::filesystem::path out_dir = cmd.output.value_or(ws->root_dir / "target" / "doc");
        const auto gen = argo::build::doc::generate_docs(pkg_docs, out_dir);
        if (!gen) {
            return std::unexpected(gen.error());
        }
        reporter.status("Documented",
                        std::format("{} module(s), {} item(s) -> {}", gen->module_count,
                                    gen->item_count, gen->index_html.string()));
        if (cmd.open) {
            argo::process::CommandSpec spec;
#ifdef _WIN32
            spec.args = {"cmd.exe", "/c", "start", "", gen->index_html.string()};
#elif defined(__APPLE__)
            spec.args = {"open", gen->index_html.string()};
#else
            spec.args = {"xdg-open", gen->index_html.string()};
#endif
            if (const auto open_res = runner.run(spec); !open_res) {
                reporter.warning(std::format("failed to open '{}': {}", gen->index_html.string(),
                                             open_res.error()));
            } else if (open_res->exit_code != 0) {
                reporter.warning(std::format("browser launcher exited with code {} for '{}'",
                                             open_res->exit_code, gen->index_html.string()));
            }
        }
        return 0;
    }

    [[nodiscard]] Result<int> operator()(const argo::cli::FuzzCommand& cmd) const {
        const auto ws = argo::build::load_workspace(cwd);
        if (!ws) {
            return std::unexpected(ws.error());
        }
        const auto members =
            argo::build::select_workspace_members(*ws, cwd, global.packages, global.workspace);
        if (!members) {
            return std::unexpected(members.error());
        }

        if (cmd.list_only) {
            std::size_t total = 0;
            const bool multi = members->size() > 1;
            for (const auto* member : *members) {
                const auto targets = argo::build::discover_fuzz_targets(member->root_dir);
                if (!targets) {
                    return std::unexpected(targets.error());
                }
                for (const auto& t : *targets) {
                    if (multi) {
                        std::println("{}: {}", member->name, t.name);
                    } else {
                        std::println("{}", t.name);
                    }
                    ++total;
                }
            }
            if (total == 0) {
                if (ws->is_workspace && !global.workspace && global.packages.empty()) {
                    std::vector<std::pair<std::string, std::vector<std::string>>> other_targets;
                    for (const auto& ws_member : ws->members) {
                        const auto targets = argo::build::discover_fuzz_targets(ws_member.root_dir);
                        if (!targets) {
                            return std::unexpected(targets.error());
                        }
                        if (!targets->empty()) {
                            std::vector<std::string> names;
                            names.reserve(targets->size());
                            for (const auto& t : *targets) {
                                names.push_back(t.name);
                            }
                            other_targets.emplace_back(ws_member.name, std::move(names));
                        }
                    }
                    if (!other_targets.empty()) {
                        std::println(
                            "(no fuzz targets found in the selected package; other workspace "
                            "members have fuzz targets:)");
                        for (const auto& [pkg_name, names] : other_targets) {
                            for (const auto& tname : names) {
                                std::println("  {}: {}", pkg_name, tname);
                            }
                        }
                        std::println(
                            "hint: pass '--workspace' or '-p <pkg>' (e.g. '-p {}') to list or run "
                            "them",
                            other_targets.front().first);
                        return 0;
                    }
                }
                std::println("(no fuzz targets found under fuzz/)");
            }
            return 0;
        }

        const argo::build::WorkspaceMember* member = nullptr;
        if (members->size() == 1) {
            member = members->front();
        } else {
            std::vector<std::pair<const argo::build::WorkspaceMember*,
                                  std::vector<argo::build::FuzzTarget>>>
                members_with_targets;
            for (const auto* m : *members) {
                auto targets = argo::build::discover_fuzz_targets(m->root_dir);
                if (!targets) {
                    return std::unexpected(targets.error());
                }
                if (!targets->empty()) {
                    members_with_targets.emplace_back(m, std::move(*targets));
                }
            }

            if (!cmd.target.empty()) {
                std::vector<const argo::build::WorkspaceMember*> owners;
                for (const auto& [m, targets] : members_with_targets) {
                    for (const auto& t : targets) {
                        if (t.name == cmd.target) {
                            owners.push_back(m);
                            break;
                        }
                    }
                }
                if (owners.empty()) {
                    if (members_with_targets.empty()) {
                        return std::unexpected(std::format(
                            "fuzz target '{}' not found (no fuzz targets exist in the selected "
                            "workspace members)",
                            cmd.target));
                    }
                    std::string avail;
                    for (const auto& [m, targets] : members_with_targets) {
                        for (const auto& t : targets) {
                            if (!avail.empty()) {
                                avail += ", ";
                            }
                            avail += std::format("{}:{}", m->name, t.name);
                        }
                    }
                    return std::unexpected(std::format(
                        "fuzz target '{}' not found in any selected workspace member "
                        "(available: {})",
                        cmd.target, avail));
                }
                if (owners.size() > 1) {
                    std::string pkg_list;
                    for (std::size_t i = 0; i < owners.size(); ++i) {
                        if (i > 0) {
                            pkg_list += ", ";
                        }
                        pkg_list += owners[i]->name;
                    }
                    return std::unexpected(std::format(
                        "fuzz target '{}' exists in multiple workspace members ({}); pass "
                        "'-p <pkg>' to disambiguate",
                        cmd.target, pkg_list));
                }
                member = owners.front();
            } else {
                if (members_with_targets.empty()) {
                    return std::unexpected(
                        "no fuzz targets found in any selected workspace member; create a "
                        "libFuzzer harness at <pkg>/fuzz/<name>.cpp");
                }
                if (members_with_targets.size() > 1) {
                    std::string cand;
                    for (std::size_t i = 0; i < members_with_targets.size(); ++i) {
                        if (i > 0) {
                            cand += ", ";
                        }
                        const auto& [m, targets] = members_with_targets[i];
                        cand += m->name;
                        cand += " (";
                        for (std::size_t j = 0; j < targets.size(); ++j) {
                            if (j > 0) {
                                cand += ", ";
                            }
                            cand += targets[j].name;
                        }
                        cand += ")";
                    }
                    return std::unexpected(std::format(
                        "multiple workspace members contain fuzz targets: {}; specify a target "
                        "name or pass '-p <pkg>'",
                        cand));
                }
                member = members_with_targets.front().first;
            }
        }

        const auto cfg = load_config(ws->root_dir);
        if (!cfg) {
            return std::unexpected(cfg.error());
        }
        const auto tc = make_toolchain(effective_toolchain_name(*cfg));
        if (!tc) {
            return std::unexpected(tc.error());
        }
        const std::string tc_name((*tc)->toolchain_id());
        const std::size_t jobs = effective_jobs(cmd.jobs, *cfg);
        const auto exec = make_exec_options(*ws, *cfg, tc_name);

        argo::build::FuzzOptions fopts;
        fopts.max_total_time = cmd.max_total_time;
        fopts.runs = cmd.runs;
        fopts.corpus_dir = cmd.corpus_dir;
        fopts.extra_args = cmd.extra_args;
        fopts.list_only = false;
        fopts.build_only = cmd.build_only;

        reporter.status(cmd.build_only ? "Building" : "Fuzzing",
                        cmd.target.empty()
                            ? member->name
                            : std::format("{} ({})", cmd.target, member->name));
        const auto res =
            argo::build::fuzz_project(member->root_dir, cmd.target, fopts, **tc, runner, jobs,
                                      exec);
        if (!res) {
            return std::unexpected(res.error());
        }
        if (cmd.build_only) {
            reporter.status("Built", std::format("fuzz target {} -> {}", res->target_name,
                                                 res->executable.string()));
        }
        return res->exit_code;
    }

    [[nodiscard]] Result<int> operator()(const argo::cli::FetchCommand&) const {
        const auto ws = argo::build::load_workspace(cwd);
        if (!ws) {
            return std::unexpected(ws.error());
        }
        const auto cfg = load_config(ws->root_dir);
        if (!cfg) {
            return std::unexpected(cfg.error());
        }

        std::vector<std::filesystem::path> roots;
        roots.reserve(ws->members.size());
        std::vector<std::string> xrepo_pkgs;
        for (const auto& m : ws->members) {
            roots.push_back(m.root_dir);
            for (const auto& xp : m.manifest.build.xrepo) {
                if (std::ranges::find(xrepo_pkgs, xp) == xrepo_pkgs.end()) {
                    xrepo_pkgs.push_back(xp);
                }
            }
        }

        argo::resolver::ResolveOptions ropts;
        ropts.include_dev = true;
        ropts.include_build = true;
        ropts.locked = global.locked;
        ropts.frozen = global.frozen;
        ropts.offline = global.offline || global.frozen;
        ropts.write_lockfile = !global.locked && !global.frozen;
        ropts.lockfile_dir = ws->root_dir;
        ropts.global_config = *cfg;
        ropts.feature_selection = argo::features::FeatureSelection{
            .requested_features = global.features,
            .all_features = global.all_features,
            .no_default_features = global.no_default_features,
        };

        reporter.status("Fetching", std::format("dependencies for {} workspace member(s)",
                                                ws->members.size()));
        const auto resolved =
            argo::resolver::resolve_multi_root_dependencies(roots, ropts, runner);
        if (!resolved) {
            return std::unexpected(resolved.error());
        }

        if (!xrepo_pkgs.empty()) {
            const auto tc = make_toolchain(effective_toolchain_name(*cfg));
            if (!tc) {
                return std::unexpected(tc.error());
            }
            const std::string tc_name((*tc)->toolchain_id());
            argo::build::XrepoOptions xopts;
            xopts.toolchain = tc_name;
            xopts.stdlib = std::string((*tc)->stdlib_name());
            xopts.mode = "debug";
            xopts.auto_install = !ropts.offline;
            xopts.offline = ropts.offline;
            if (auto xr = argo::build::resolve_xrepo_packages(xrepo_pkgs, xopts, runner); !xr) {
                return std::unexpected(xr.error());
            }
        }

        const std::size_t dep_count = resolved->packages.size();
        if (xrepo_pkgs.empty()) {
            reporter.status("Fetched", std::format("{} package(s)", dep_count));
        } else {
            reporter.status("Fetched", std::format("{} package(s), {} xrepo package(s)",
                                                   dep_count, xrepo_pkgs.size()));
        }
        return 0;
    }

    [[nodiscard]] Result<int> operator()(const argo::cli::MetadataCommand& cmd) const {
        const auto ws = argo::build::load_workspace(cwd);
        if (!ws) {
            return std::unexpected(ws.error());
        }
        const auto cfg = load_config(ws->root_dir);
        if (!cfg) {
            return std::unexpected(cfg.error());
        }

        argo::build::MetadataOptions mopts;
        mopts.format_version = cmd.format_version;
        mopts.no_deps = cmd.no_deps;
        mopts.locked = global.locked;
        mopts.frozen = global.frozen;
        mopts.offline = global.offline || global.frozen;
        mopts.global_config = *cfg;
        mopts.feature_selection = argo::features::FeatureSelection{
            .requested_features = global.features,
            .all_features = global.all_features,
            .no_default_features = global.no_default_features,
        };

        const auto json = argo::build::format_workspace_metadata_json(*ws, mopts, runner);
        if (!json) {
            return std::unexpected(json.error());
        }
        std::println("{}", *json);
        return 0;
    }

    [[nodiscard]] Result<int> operator()(const argo::cli::BloatCommand& cmd) const {
        argo::build::BloatOptions bloat_opts;
        bloat_opts.top_n = cmd.top_n;
        bloat_opts.group_by = cmd.group_by;
        bloat_opts.format = cmd.format;
        if (cmd.warn_symbol_size) {
            const auto sz = argo::build::parse_byte_size(*cmd.warn_symbol_size);
            if (!sz) {
                return std::unexpected(std::format("invalid --warn-symbol-size: {}", sz.error()));
            }
            bloat_opts.warn_symbol_size = *sz;
        }
        if (cmd.max_symbol_size) {
            const auto sz = argo::build::parse_byte_size(*cmd.max_symbol_size);
            if (!sz) {
                return std::unexpected(std::format("invalid --max-symbol-size: {}", sz.error()));
            }
            bloat_opts.max_symbol_size = *sz;
        }

        const auto ws = load_ws(cwd);
        if (!ws) {
            return std::unexpected(ws.error());
        }
        const auto members =
            argo::build::select_workspace_members(*ws, cwd, global.packages, global.workspace);
        if (!members) {
            return std::unexpected(members.error());
        }
        const auto cfg = load_config(ws->root_dir);
        if (!cfg) {
            return std::unexpected(cfg.error());
        }
        const auto tc = make_toolchain(effective_toolchain_name(*cfg));
        if (!tc) {
            return std::unexpected(tc.error());
        }
        const std::string tc_name((*tc)->toolchain_id());
        const std::size_t jobs = effective_jobs(cmd.jobs, *cfg);
        if (auto lk = sync_workspace_lockfile(*ws, *cfg); !lk) {
            return std::unexpected(lk.error());
        }

        const std::string profile_str(argo::build::profile_dir_name(cmd.profile));
        const bool multi_member = members->size() > 1;
        std::vector<argo::build::BloatReport> reports;
        bool any_max_exceeded = false;

        for (const auto* member : *members) {
            auto exec = make_exec_options(*ws, *cfg, tc_name);
            exec.include_binaries = true;
            exec.sync_compdb = !ws->is_workspace;

            reporter.status("Building", std::format("{} v{} ({})", member->name,
                                                    member->manifest.package.version,
                                                    member->root_dir.string()));
            const auto built =
                argo::build::build_project(member->root_dir, cmd.profile, **tc, runner, jobs, exec);
            if (!built) {
                return std::unexpected(built.error());
            }

            std::string bin_name;
            std::filesystem::path bin_path;
            if (cmd.bin) {
                const auto it = built->binaries.find(*cmd.bin);
                if (it == built->binaries.end()) {
                    if (multi_member) {
                        continue;
                    }
                    return std::unexpected(std::format("no binary target named '{}'", *cmd.bin));
                }
                bin_name = it->first;
                bin_path = it->second;
            } else if (built->executable) {
                bin_path = *built->executable;
                bin_name = bin_path.filename().string();
                for (const auto& [name, path] : built->binaries) {
                    if (path == bin_path) {
                        bin_name = name;
                        break;
                    }
                }
            } else if (built->binaries.empty()) {
                if (multi_member) {
                    continue;
                }
                return std::unexpected(
                    std::format("package '{}' has no binary target to analyze", member->name));
            } else {
                if (multi_member) {
                    continue;
                }
                return std::unexpected(
                    "multiple binary targets found; specify one with '--bin <name>'");
            }

            const auto snapshot_path =
                ws->root_dir / "target" / "argo-bloat" /
                std::format("{}-{}-{}.json", member->name, bin_name, profile_str);
            reporter.status("Analyzing", bin_path.string());
            auto report = argo::build::analyze_binary_bloat(bin_path, bloat_opts, runner,
                                                            snapshot_path);
            if (!report) {
                return std::unexpected(report.error());
            }
            if (report->max_exceeded_count > 0) {
                any_max_exceeded = true;
            }
            reports.push_back(std::move(*report));
        }

        if (reports.empty()) {
            if (cmd.bin) {
                return std::unexpected(std::format(
                    "no binary target named '{}' found in selected workspace members", *cmd.bin));
            }
            return std::unexpected("no binary targets found in selected workspace members");
        }

        if (cmd.format == "json") {
            if (reports.size() == 1) {
                std::print("{}", argo::build::format_bloat_json(reports.front(), bloat_opts));
            } else {
                std::println("[");
                for (std::size_t i = 0; i < reports.size(); ++i) {
                    std::string item = argo::build::format_bloat_json(reports[i], bloat_opts);
                    while (!item.empty() && (item.back() == '\n' || item.back() == '\r')) {
                        item.pop_back();
                    }
                    std::println("{}{}", item, (i + 1 < reports.size()) ? "," : "");
                }
                std::println("]");
            }
        } else {
            for (std::size_t i = 0; i < reports.size(); ++i) {
                if (i > 0) {
                    std::println("");
                }
                std::print("{}", argo::build::format_bloat_text(reports[i], bloat_opts));
            }
        }
        return any_max_exceeded ? 1 : 0;
    }

    [[nodiscard]] Result<int> operator()(const argo::cli::MigrateCommand& cmd) const {
        argo::build::MigrateOptions opts;
        opts.from = cmd.from;
        opts.output = cmd.output;
        opts.dry_run = cmd.dry_run;
        opts.force = cmd.force;
        opts.deps_only = cmd.deps_only;
        opts.no_configure = cmd.no_configure;
        opts.edition_override = cmd.edition;

        const auto report = argo::build::migrate_project(cwd, opts, runner);
        if (!report) {
            return std::unexpected(report.error());
        }

        if (cmd.dry_run) {
            std::print("{}", report->generated_toml);
            if (!report->generated_toml.empty() && report->generated_toml.back() != '\n') {
                std::println("");
            }
            if (report->generated_build_cpp && !report->generated_build_cpp->empty()) {
                reporter.status("Note", "build.cpp scaffold generated (skipped in --dry-run)");
            }
            for (const auto& note : report->notes) {
                reporter.status("Note", note);
            }
            return 0;
        }

        const std::string written =
            report->written_path.empty() ? std::string("Argo.toml") : report->written_path.string();
        reporter.status("Migrated",
                        std::format("{} -> {} ({} target(s), {} dep(s))", report->source_kind,
                                    written, report->detected_targets.size(),
                                    report->imported_deps.size()));
        if (report->generated_build_cpp && !report->generated_build_cpp->empty()) {
            const auto build_cpp_path = cwd / "build.cpp";
            if (const auto ex = argo::fs::exists(build_cpp_path); ex && *ex) {
                reporter.status("Generated", build_cpp_path.string());
            } else {
                reporter.status("Note",
                                "build.cpp scaffold suggested for generated headers (use "
                                "'--dry-run' or '--force' to inspect/write)");
            }
        }
        for (const auto& note : report->notes) {
            reporter.status("Note", note);
        }
        return 0;
    }
};

[[nodiscard]] Result<int> run(std::span<const std::string_view> args) {
    const auto inv = argo::cli::parse_invocation(args);
    if (!inv) {
        if (inv.error().starts_with("unknown command '")) {
            if (const auto ext = argo::cli::resolve_external_subcommand(args)) {
                argo::process::NativeProcessRunner raw_runner;
                argo::process::CommandSpec spec;
                spec.args.reserve(1 + ext->forwarded_args.size());
                spec.args.push_back(ext->executable.string());
                for (const auto& a : ext->forwarded_args) {
                    spec.args.push_back(a);
                }
                spec.capture_output = false;
                const auto res = raw_runner.run(spec);
                if (!res) {
                    return std::unexpected(res.error());
                }
                return res->exit_code;
            }
        }
        return std::unexpected(inv.error());
    }
    auto cwd = current_working_dir();
    if (!cwd) {
        return std::unexpected(cwd.error());
    }

    const argo::ui::Reporter reporter(inv->global.verbosity, inv->global.color);
    VerboseProcessRunner runner(&reporter);
    const Dispatcher dispatcher{
        .cwd = std::move(*cwd),
        .global = inv->global,
        .reporter = reporter,
        .runner = runner,
    };
    return std::visit(dispatcher, inv->command);
}

} // namespace

int main(int argc, char* argv[]) {
    argo::ui::init_console();
    try {
        const auto args = collect_args(argc, argv);
        const auto res = run(args);
        if (!res) {
            const argo::ui::Reporter err_rep(argo::ui::Verbosity::Normal,
                                             argo::ui::ColorMode::Auto);
            err_rep.error(res.error());
            return 1;
        }
        return *res;
    } catch (const std::exception& ex) {
        std::println(std::cerr, "fatal: {}", ex.what());
        return 1;
    }
}
