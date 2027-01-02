import std;
import argo.test;
import argo.fs;
import argo.global_config;

int main() {
    argo::test::Context ctx;

    // 1. Direct parse_global_config
    {
        constexpr std::string_view kConfig =
            "[build]\n"
            "toolchain = \"gcc\"\n"
            "wrapper = \"sccache\"\n"
            "jobs = 8\n"
            "\n"
            "[registries]\n"
            "default = \"local\"\n"
            "\n"
            "[registries.local]\n"
            "index = \"file:///var/tmp/argo-local-registry/index\"\n";

        const auto cfg = argo::config::parse_global_config(kConfig);
        ctx.expect(cfg.has_value(), "valid config.toml parses cleanly");
        if (cfg) {
            ctx.expect_eq(cfg->toolchain, std::string("gcc"), "toolchain == gcc");
            ctx.expect_eq(cfg->wrapper, std::string("sccache"), "wrapper == sccache");
            ctx.expect(cfg->jobs == std::optional<std::size_t>{8}, "jobs == 8");
            ctx.expect_eq(cfg->default_registry, std::string("local"), "default_registry == local");
            ctx.expect(cfg->registries.contains("local") &&
                           cfg->registries.at("local") ==
                               "file:///var/tmp/argo-local-registry/index",
                       "registries.local.index");
        }

        // Valid Windows toolchains (`msvc`, `clang-cl`) accepted
        const auto msvc_cfg =
            argo::config::parse_global_config("[build]\ntoolchain = \"msvc\"\n");
        ctx.expect(msvc_cfg.has_value() && msvc_cfg->toolchain == "msvc",
                   "msvc toolchain accepted in config.toml");
        const auto clang_cl_cfg =
            argo::config::parse_global_config("[build]\ntoolchain = \"clang-cl\"\n");
        ctx.expect(clang_cl_cfg.has_value() && clang_cl_cfg->toolchain == "clang-cl",
                   "clang-cl toolchain accepted in config.toml");

        // Validation errors
        ctx.expect(
            !argo::config::parse_global_config("[build]\ntoolchain = \"unknown_tc\"\n").has_value(),
            "invalid toolchain rejected");
        ctx.expect(!argo::config::parse_global_config("[build]\njobs = 0\n").has_value(),
                   "jobs == 0 rejected");
        ctx.expect(!argo::config::parse_global_config("[build]\njobs = -4\n").has_value(),
                   "negative jobs rejected");
        ctx.expect(!argo::config::parse_global_config("[registries]\ndefault = \"\"\n").has_value(),
                   "empty registries.default rejected");
        ctx.expect(
            !argo::config::parse_global_config("[registries.bad]\nindex = \"\"\n").has_value(),
            "empty registry index rejected");
    }

    // 2. Spec §2.4 precedence: defaults < global user config < workspace config < env vars
    {
        auto tmp = argo::test::TempDir::create("global_config");
        ctx.expect(tmp.has_value(), "TempDir created for global_config_test");
        if (tmp) {
            const auto home_dir = tmp->path() / "argo_home";
            const auto ws_dir = tmp->path() / "workspace";
            ctx.expect(argo::fs::create_directories(home_dir).has_value(), "create home_dir");
            ctx.expect(argo::fs::create_directories(ws_dir / ".argo").has_value(),
                       "create ws/.argo");

            // Write global user config
            ctx.expect(argo::fs::write_text_file(home_dir / "config.toml",
                                                 "[build]\n"
                                                 "toolchain = \"clang\"\n"
                                                 "wrapper = \"ccache\"\n"
                                                 "jobs = 4\n"
                                                 "[registries]\n"
                                                 "default = \"global-reg\"\n"
                                                 "[registries.global-reg]\n"
                                                 "index = \"file:///global/index\"\n")
                           .has_value(),
                       "write global config.toml");

            // Write workspace config overriding toolchain, jobs, and adding/overriding registries
            ctx.expect(argo::fs::write_text_file(ws_dir / ".argo" / "config.toml",
                                                 "[build]\n"
                                                 "toolchain = \"gcc\"\n"
                                                 "jobs = 16\n"
                                                 "[registries]\n"
                                                 "default = \"ws-reg\"\n"
                                                 "[registries.ws-reg]\n"
                                                 "index = \"file:///ws/index\"\n")
                           .has_value(),
                       "write workspace config.toml");

            // 2a. Global + workspace without env overrides
            const argo::config::EnvSnapshot clean_env{};
            const auto merged = argo::config::load_global_config(ws_dir, home_dir, clean_env);
            ctx.expect(merged.has_value(), "load_global_config merges global + workspace");
            if (merged) {
                ctx.expect_eq(merged->toolchain, std::string("gcc"),
                              "workspace toolchain overrides global");
                ctx.expect_eq(merged->wrapper, std::string("ccache"),
                              "global wrapper inherited when unset in workspace");
                ctx.expect(merged->jobs == std::optional<std::size_t>{16},
                           "workspace jobs overrides global");
                ctx.expect_eq(merged->default_registry, std::string("ws-reg"),
                              "workspace default_registry overrides global");
                ctx.expect(merged->registries.contains("global-reg") &&
                               merged->registries.contains("ws-reg"),
                           "registries merge both global and workspace entries");
            }

            // 2b. Env overrides beat workspace config
            argo::config::EnvSnapshot env_with_overrides;
            env_with_overrides.argo_toolchain = "clang";
            env_with_overrides.argo_wrapper = "sccache";
            const auto with_env =
                argo::config::load_global_config(ws_dir, home_dir, env_with_overrides);
            ctx.expect(with_env.has_value(), "env overrides apply cleanly");
            if (with_env) {
                ctx.expect_eq(with_env->toolchain, std::string("clang"),
                              "ARGO_TOOLCHAIN overrides workspace");
                ctx.expect_eq(with_env->wrapper, std::string("sccache"),
                              "ARGO_WRAPPER overrides global");
            }

            // 2b2. ARGO_TOOLCHAIN accepts msvc and clang-cl
            {
                argo::config::EnvSnapshot env_msvc;
                env_msvc.argo_toolchain = "msvc";
                const auto r_msvc = argo::config::load_global_config(ws_dir, home_dir, env_msvc);
                ctx.expect(r_msvc.has_value() && r_msvc->toolchain == "msvc",
                           "ARGO_TOOLCHAIN=msvc accepted");

                argo::config::EnvSnapshot env_ccl;
                env_ccl.argo_toolchain = "clang-cl";
                const auto r_ccl = argo::config::load_global_config(ws_dir, home_dir, env_ccl);
                ctx.expect(r_ccl.has_value() && r_ccl->toolchain == "clang-cl",
                           "ARGO_TOOLCHAIN=clang-cl accepted");
            }

            // 2c. Invalid ARGO_TOOLCHAIN env value fails
            argo::config::EnvSnapshot bad_env;
            bad_env.argo_toolchain = "unknown_tc";
            ctx.expect(!argo::config::load_global_config(ws_dir, home_dir, bad_env).has_value(),
                       "invalid ARGO_TOOLCHAIN rejected");

            // 2c2. Windows USERPROFILE fallback when ARGO_HOME and HOME are unset
            {
                const auto profile_dir = tmp->path() / "win_userprofile";
                const auto unix_home_dir = tmp->path() / "unix_home";
                ctx.expect(argo::fs::create_directories(profile_dir / ".argo").has_value(),
                           "create win_userprofile/.argo");
                ctx.expect(argo::fs::create_directories(unix_home_dir / ".argo").has_value(),
                           "create unix_home/.argo");
                ctx.expect(argo::fs::write_text_file(profile_dir / ".argo" / "config.toml",
                                                     "[build]\ntoolchain = \"msvc\"\njobs = 6\n")
                               .has_value(),
                           "write userprofile config.toml");
                ctx.expect(argo::fs::write_text_file(unix_home_dir / ".argo" / "config.toml",
                                                     "[build]\ntoolchain = \"clang\"\njobs = 12\n")
                               .has_value(),
                           "write unix home config.toml");

                argo::config::EnvSnapshot win_env;
                win_env.userprofile = profile_dir.string();
                const auto win_cfg =
                    argo::config::load_global_config({}, std::nullopt, win_env);
                ctx.expect(win_cfg.has_value(),
                           "load_global_config falls back to USERPROFILE/.argo/config.toml");
                if (win_cfg) {
                    ctx.expect_eq(win_cfg->toolchain, std::string("msvc"),
                                  "USERPROFILE config toolchain == msvc");
                    ctx.expect(win_cfg->jobs == std::optional<std::size_t>{6},
                               "USERPROFILE config jobs == 6");
                }

                // HOME takes precedence over USERPROFILE when both are set
                win_env.home = unix_home_dir.string();
                const auto home_wins =
                    argo::config::load_global_config({}, std::nullopt, win_env);
                ctx.expect(home_wins.has_value() && home_wins->toolchain == "clang" &&
                               home_wins->jobs == std::optional<std::size_t>{12},
                           "HOME takes precedence over USERPROFILE");
            }

            // 2d. Missing config files gracefully return defaults
            const auto empty_ws = tmp->path() / "no_config_here";
            const auto def_cfg = argo::config::load_global_config(empty_ws, empty_ws, clean_env);
            ctx.expect(def_cfg.has_value(), "missing config files return default GlobalConfig");
            if (def_cfg) {
                ctx.expect(def_cfg->toolchain.empty() && def_cfg->wrapper.empty() &&
                               !def_cfg->jobs.has_value() && def_cfg->registries.empty(),
                           "default GlobalConfig is empty");
            }
        }
    }

    // 3. InstalledManifest (`.argo-crates.toml`) parse, deterministic serialize, atomic save/load
    {
        auto tmp = argo::test::TempDir::create("installed_manifest");
        ctx.expect(tmp.has_value(), "TempDir created for installed_manifest");
        if (tmp) {
            argo::config::InstalledManifest m;
            m.installs = {
                {"tool-b", "1.0.0", "registry+file:///reg", {"b-cli", "a-cli"}},
                {"argo", "0.2.0", "path+/var/tmp/projects/argo", {"argo"}},
            };

            const auto path = tmp->path() / ".argo-crates.toml";
            ctx.expect(argo::config::save_installed_manifest_atomic(path, m).has_value(),
                       "save_installed_manifest_atomic succeeds");

            const auto loaded = argo::config::load_installed_manifest(path);
            ctx.expect(loaded.has_value(), "load_installed_manifest succeeds");
            if (loaded) {
                ctx.expect_eq(loaded->version, std::int64_t{1}, "installed manifest version == 1");
                ctx.expect_eq(loaded->installs.size(), std::size_t{2}, "2 installed packages");
                if (loaded->installs.size() == 2) {
                    ctx.expect_eq(loaded->installs[0].name, std::string("argo"),
                                  "sorted[0] == argo");
                    ctx.expect_eq(loaded->installs[1].name, std::string("tool-b"),
                                  "sorted[1] == tool-b");
                    ctx.expect_eq(loaded->installs[1].bins[0], std::string("a-cli"),
                                  "bins sorted[0] == a-cli");
                    ctx.expect_eq(loaded->installs[1].bins[1], std::string("b-cli"),
                                  "bins sorted[1] == b-cli");
                }
            }
        }

        // Invalid installed manifests
        ctx.expect(!argo::config::parse_installed_manifest("version = 99\n").has_value(),
                   "unsupported .argo-crates.toml version rejected");
        ctx.expect(!argo::config::parse_installed_manifest(
                        "version = 1\n[[installs]]\nversion = \"1.0\"\n")
                        .has_value(),
                   "install missing name rejected");
        ctx.expect(!argo::config::parse_installed_manifest(
                        "version = 1\n[[installs]]\nname = \"x\"\nversion = \"1.0\"\nbins = [1]\n")
                        .has_value(),
                   "install with non-string bins rejected");
    }

    // 4. v0.5 CAS config (`[build].cas`, `[build].cas_max_mb`, `ARGO_CAS`, `ARGO_CAS_MAX_MB`)
    //    and `sparse+` registry index URL validation
    {
        // parse_cas_bool unit checks
        ctx.expect(argo::config::parse_cas_bool("1") == std::expected<bool, std::string>(true),
                   "parse_cas_bool('1') == true");
        ctx.expect(argo::config::parse_cas_bool("TRUE") == std::expected<bool, std::string>(true),
                   "parse_cas_bool('TRUE') == true");
        ctx.expect(argo::config::parse_cas_bool("on") == std::expected<bool, std::string>(true),
                   "parse_cas_bool('on') == true");
        ctx.expect(argo::config::parse_cas_bool("0") == std::expected<bool, std::string>(false),
                   "parse_cas_bool('0') == false");
        ctx.expect(argo::config::parse_cas_bool("False") == std::expected<bool, std::string>(false),
                   "parse_cas_bool('False') == false");
        ctx.expect(argo::config::parse_cas_bool("off") == std::expected<bool, std::string>(false),
                   "parse_cas_bool('off') == false");
        ctx.expect(!argo::config::parse_cas_bool("maybe").has_value(),
                   "parse_cas_bool('maybe') rejected");

        // TOML parsing with cas + cas_max_mb + sparse+ registries
        constexpr std::string_view kCasCfg = "[build]\n"
                                             "cas = true\n"
                                             "cas_max_mb = 512\n"
                                             "\n"
                                             "[registries.sp-https]\n"
                                             "index = \"sparse+https://index.example.org/\"\n"
                                             "[registries.sp-http]\n"
                                             "index = \"sparse+http://127.0.0.1:9000/\"\n"
                                             "[registries.sp-file]\n"
                                             "index = \"sparse+file:///var/cache/sparse/\"\n";
        const auto parsed = argo::config::parse_global_config(kCasCfg);
        ctx.expect(parsed.has_value(), "config with CAS and sparse+ registries parses");
        if (parsed) {
            ctx.expect(parsed->cas == std::optional<bool>{true}, "cfg.cas == true");
            ctx.expect(parsed->cas_max_mb == std::optional<std::size_t>{512},
                       "cfg.cas_max_mb == 512");
            ctx.expect_eq(parsed->registries.at("sp-https"),
                          std::string("sparse+https://index.example.org/"), "sp-https index");
            ctx.expect_eq(parsed->registries.at("sp-http"),
                          std::string("sparse+http://127.0.0.1:9000/"), "sp-http index");
            ctx.expect_eq(parsed->registries.at("sp-file"),
                          std::string("sparse+file:///var/cache/sparse/"), "sp-file index");
        }

        // Validation errors for CAS and sparse+
        ctx.expect(!argo::config::parse_global_config("[build]\ncas = 1\n").has_value(),
                   "non-bool build.cas rejected");
        ctx.expect(!argo::config::parse_global_config("[build]\ncas_max_mb = 8\n").has_value(),
                   "build.cas_max_mb < 16 rejected");
        ctx.expect(
            !argo::config::parse_global_config("[registries.bad]\nindex = \"sparse+ssh://x\"\n")
                 .has_value(),
            "unsupported sparse+ssh:// rejected");
        ctx.expect(!argo::config::parse_global_config("[registries.bad]\nindex = \"sparse+\"\n")
                        .has_value(),
                   "empty sparse+ rejected");

        // Precedence: global user config < workspace config < ARGO_CAS / ARGO_CAS_MAX_MB
        auto tmp = argo::test::TempDir::create("global_config_cas");
        ctx.expect(tmp.has_value(), "TempDir created for CAS config precedence");
        if (tmp) {
            const auto home_dir = tmp->path() / "home";
            const auto ws_dir = tmp->path() / "ws";
            ctx.expect(argo::fs::create_directories(home_dir).has_value(), "create home");
            ctx.expect(argo::fs::create_directories(ws_dir / ".argo").has_value(),
                       "create ws/.argo");
            ctx.expect(argo::fs::write_text_file(home_dir / "config.toml",
                                                 "[build]\ncas = true\ncas_max_mb = 1024\n")
                           .has_value(),
                       "write global cas config");
            ctx.expect(argo::fs::write_text_file(ws_dir / ".argo" / "config.toml",
                                                 "[build]\ncas = false\ncas_max_mb = 2048\n")
                           .has_value(),
                       "write ws cas config");

            const argo::config::EnvSnapshot no_env{};
            const auto ws_wins = argo::config::load_global_config(ws_dir, home_dir, no_env);
            ctx.expect(ws_wins.has_value(), "workspace CAS config merges over global");
            if (ws_wins) {
                ctx.expect(ws_wins->cas == std::optional<bool>{false},
                           "workspace cas=false overrides global cas=true");
                ctx.expect(ws_wins->cas_max_mb == std::optional<std::size_t>{2048},
                           "workspace cas_max_mb overrides global");
            }

            argo::config::EnvSnapshot env_cas;
            env_cas.argo_cas = "on";
            env_cas.argo_cas_max_mb = "8192";
            const auto env_wins = argo::config::load_global_config(ws_dir, home_dir, env_cas);
            ctx.expect(env_wins.has_value(), "ARGO_CAS and ARGO_CAS_MAX_MB override config files");
            if (env_wins) {
                ctx.expect(env_wins->cas == std::optional<bool>{true},
                           "ARGO_CAS=on overrides workspace cas=false");
                ctx.expect(env_wins->cas_max_mb == std::optional<std::size_t>{8192},
                           "ARGO_CAS_MAX_MB=8192 overrides workspace cas_max_mb");
            }

            argo::config::EnvSnapshot bad_cas_env;
            bad_cas_env.argo_cas = "invalid";
            ctx.expect(!argo::config::load_global_config(ws_dir, home_dir, bad_cas_env).has_value(),
                       "invalid ARGO_CAS env fails");

            argo::config::EnvSnapshot bad_mb_env;
            bad_mb_env.argo_cas_max_mb = "4";
            ctx.expect(!argo::config::load_global_config(ws_dir, home_dir, bad_mb_env).has_value(),
                       "ARGO_CAS_MAX_MB < 16 fails");
        }
    }

    return ctx.summary();
}
