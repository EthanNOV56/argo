import std;
import argo.test;
import argo.fs;
import argo.manifest;
import argo.build.workspace;

namespace {

void write_file_checked(argo::test::Context& ctx, const std::filesystem::path& path,
                        std::string_view content) {
    ctx.expect(argo::fs::create_directories(path.parent_path()).has_value(), "mkdir parent");
    ctx.expect(argo::fs::write_text_file(path, content).has_value(), "write test file");
}

} // namespace

int main() {
    argo::test::Context ctx;

    // 1. Glob matching (`*`, `**`, `?`)
    {
        ctx.expect(argo::build::match_glob("crates/*", "crates/argo-core"),
                   "crates/* matches single segment");
        ctx.expect(!argo::build::match_glob("crates/*", "crates/a/b"), "crates/* does not cross /");
        ctx.expect(argo::build::match_glob("crates/**", "crates/a"),
                   "crates/** matches 1 nested segment");
        ctx.expect(argo::build::match_glob("crates/**", "crates/a/b/c"),
                   "crates/** matches deep path");
        ctx.expect(!argo::build::match_glob("crates/**", "crates"),
                   "crates/** does not match bare prefix");
        ctx.expect(argo::build::match_glob("crates/**/pkg", "crates/pkg"),
                   "crates/**/pkg matches 0 intermediate segments");
        ctx.expect(argo::build::match_glob("crates/**/pkg", "crates/sub/deep/pkg"),
                   "crates/**/pkg matches 2 intermediate segments");
        ctx.expect(argo::build::match_glob("**/pkg", "pkg"), "**/pkg matches top-level pkg");
        ctx.expect(argo::build::match_glob("**/pkg", "a/b/pkg"), "**/pkg matches nested pkg");
        ctx.expect(argo::build::match_glob("tools/t?st", "tools/test"), "? matches single char");
        ctx.expect(!argo::build::match_glob("tools/t?st", "tools/t/st"), "? does not match /");
        ctx.expect(argo::build::match_glob("**", "anything/at/all"), "** matches everything");
    }

    // 2. Virtual workspace with globs, exclude, workspace inheritance, and member selection
    {
        auto tmp = argo::test::TempDir::create("workspace_virtual");
        ctx.expect(tmp.has_value(), "TempDir created for virtual workspace");
        if (tmp) {
            const auto ws_root = tmp->path();
            write_file_checked(ctx, ws_root / "Argo.toml",
                               "[workspace]\n"
                               "members = [\"crates/*\", \"tools/**\"]\n"
                               "exclude = [\"crates/experimental\"]\n"
                               "default-members = [\"crates/app-cli\"]\n"
                               "\n"
                               "[workspace.package]\n"
                               "version = \"0.4.0\"\n"
                               "edition = \"23\"\n"
                               "description = \"Argo virtual workspace\"\n"
                               "\n"
                               "[workspace.dependencies]\n"
                               "core-lib = { path = \"crates/core-lib\" }\n"
                               "fmt-ext = \"^1.5\"\n");

            write_file_checked(ctx, ws_root / "crates/core-lib/Argo.toml",
                               "[package]\n"
                               "name = \"core-lib\"\n"
                               "version = { workspace = true }\n"
                               "edition = { workspace = true }\n");

            write_file_checked(ctx, ws_root / "crates/app-cli/Argo.toml",
                               "[package]\n"
                               "name = \"app-cli\"\n"
                               "version = { workspace = true }\n"
                               "description = { workspace = true }\n"
                               "[dependencies]\n"
                               "core-lib = { workspace = true }\n"
                               "fmt-ext = { workspace = true }\n");

            write_file_checked(ctx, ws_root / "crates/experimental/Argo.toml",
                               "[package]\n"
                               "name = \"experimental\"\n"
                               "version = \"0.0.1\"\n");

            write_file_checked(ctx, ws_root / "tools/bench/helper/Argo.toml",
                               "[package]\n"
                               "name = \"bench-helper\"\n"
                               "version = \"0.1.0\"\n");

            // Discovery from inside a nested member subdirectory finds workspace root
            const auto nested_src = ws_root / "crates/app-cli/src";
            ctx.expect(argo::fs::create_directories(nested_src).has_value(), "mkdir nested src");
            const auto found_root = argo::build::find_workspace_root(nested_src);
            ctx.expect(found_root.has_value(), "find_workspace_root succeeds from nested src");
            if (found_root) {
                std::error_code ec;
                ctx.expect(*found_root == std::filesystem::weakly_canonical(ws_root, ec),
                           "found workspace root matches ws_root");
            }

            const auto loaded = argo::build::load_workspace(nested_src);
            ctx.expect(loaded.has_value(), "load_workspace succeeds on virtual workspace");
            if (loaded) {
                ctx.expect(loaded->is_workspace, "is_workspace == true");
                ctx.expect(loaded->is_virtual, "is_virtual == true");
                ctx.expect_eq(loaded->members.size(), std::size_t{3},
                              "3 members (excluded crates/experimental)");
                ctx.expect_eq(loaded->default_members.size(), std::size_t{1}, "1 default member");
                if (!loaded->default_members.empty()) {
                    ctx.expect_eq(loaded->default_members[0], std::string("app-cli"),
                                  "default member is app-cli");
                }

                // Verify workspace inheritance materialized on app-cli
                const auto it = std::ranges::find_if(
                    loaded->members,
                    [](const argo::build::WorkspaceMember& m) { return m.name == "app-cli"; });
                ctx.expect(it != loaded->members.end(), "app-cli present");
                if (it != loaded->members.end()) {
                    ctx.expect_eq(it->manifest.package.version, std::string("0.4.0"),
                                  "app-cli inherited version");
                    ctx.expect_eq(it->manifest.package.description,
                                  std::string("Argo virtual workspace"),
                                  "app-cli inherited description");
                    ctx.expect_eq(it->manifest.dependencies.size(), std::size_t{2},
                                  "app-cli has 2 resolved deps");
                    if (it->manifest.dependencies.size() == 2) {
                        ctx.expect(it->manifest.dependencies[0].kind ==
                                           argo::manifest::DependencyKind::Path &&
                                       it->manifest.dependencies[0].path ==
                                           loaded->root_dir / "crates/core-lib",
                                   "inherited path dep resolved against workspace root");
                        ctx.expect(it->manifest.dependencies[1].kind ==
                                           argo::manifest::DependencyKind::Registry &&
                                       it->manifest.dependencies[1].version_req == "^1.5",
                                   "inherited registry dep resolved");
                    }
                }

                // Selection 1: at workspace root -> default-members (app-cli)
                const auto sel_root = argo::build::select_workspace_members(*loaded, ws_root);
                ctx.expect(sel_root.has_value() && sel_root->size() == 1 &&
                               (*sel_root)[0]->name == "app-cli",
                           "selection at root uses default-members");

                // Selection 2: inside core-lib dir -> core-lib
                const auto sel_cwd =
                    argo::build::select_workspace_members(*loaded, ws_root / "crates/core-lib");
                ctx.expect(sel_cwd.has_value() && sel_cwd->size() == 1 &&
                               (*sel_cwd)[0]->name == "core-lib",
                           "selection inside member dir picks that member");

                // Selection 3: --workspace -> all 3 members in topological order
                // (`app-cli` depends on `core-lib` via workspace inheritance, so `core-lib` precedes `app-cli`)
                const auto sel_all =
                    argo::build::select_workspace_members(*loaded, ws_root, {}, true);
                ctx.expect(sel_all.has_value() && sel_all->size() == 3 &&
                               (*sel_all)[0]->name == "bench-helper" &&
                               (*sel_all)[1]->name == "core-lib" &&
                               (*sel_all)[2]->name == "app-cli",
                           "--workspace selects all 3 members in topological order");

                // Selection 4: -p bench-helper -p core-lib
                const std::vector<std::string> req_pkgs{"bench-helper", "core-lib"};
                const auto sel_p =
                    argo::build::select_workspace_members(*loaded, ws_root, req_pkgs, false);
                ctx.expect(sel_p.has_value() && sel_p->size() == 2 &&
                               (*sel_p)[0]->name == "bench-helper" &&
                               (*sel_p)[1]->name == "core-lib",
                           "-p selects requested packages");

                // Selection 4b: -p app-cli -p core-lib orders core-lib before app-cli
                const std::vector<std::string> req_dep_pkgs{"app-cli", "core-lib"};
                const auto sel_p_topo =
                    argo::build::select_workspace_members(*loaded, ws_root, req_dep_pkgs, false);
                ctx.expect(sel_p_topo.has_value() && sel_p_topo->size() == 2 &&
                               (*sel_p_topo)[0]->name == "core-lib" &&
                               (*sel_p_topo)[1]->name == "app-cli",
                           "-p multi-package selection preserves topological order");

                // Selection 5: unknown -p fails
                const std::vector<std::string> bad_pkg{"nonexistent"};
                ctx.expect(!argo::build::select_workspace_members(*loaded, ws_root, bad_pkg, false)
                                .has_value(),
                           "unknown -p fails");
            }
        }
    }

    // 3. Root-package workspace (both [package] and [workspace], no default-members)
    {
        auto tmp = argo::test::TempDir::create("workspace_root_pkg");
        ctx.expect(tmp.has_value(), "TempDir created for root-package workspace");
        if (tmp) {
            const auto ws_root = tmp->path();
            write_file_checked(ctx, ws_root / "Argo.toml",
                               "[package]\n"
                               "name = \"root-app\"\n"
                               "version = \"1.0.0\"\n"
                               "[workspace]\n"
                               "members = [\"sub\"]\n");
            write_file_checked(ctx, ws_root / "sub/Argo.toml",
                               "[package]\n"
                               "name = \"sub-lib\"\n"
                               "version = \"0.1.0\"\n");

            const auto loaded = argo::build::load_workspace(ws_root);
            ctx.expect(loaded.has_value(), "root-package workspace loads");
            if (loaded) {
                ctx.expect(loaded->is_workspace && !loaded->is_virtual,
                           "non-virtual workspace flags");
                ctx.expect_eq(loaded->members.size(), std::size_t{2},
                              "root package + sub member = 2");

                const auto sel_root = argo::build::select_workspace_members(*loaded, ws_root);
                ctx.expect(sel_root.has_value() && sel_root->size() == 1 &&
                               (*sel_root)[0]->name == "root-app",
                           "root-package workspace defaults to root package at root");
            }
        }
    }

    // 4. Duplicate member package name rejected
    {
        auto tmp = argo::test::TempDir::create("workspace_dup");
        ctx.expect(tmp.has_value(), "TempDir created for duplicate member test");
        if (tmp) {
            const auto ws_root = tmp->path();
            write_file_checked(ctx, ws_root / "Argo.toml",
                               "[workspace]\nmembers = [\"a\", \"b\"]\n");
            write_file_checked(ctx, ws_root / "a/Argo.toml",
                               "[package]\nname = \"same\"\nversion = \"0.1.0\"\n");
            write_file_checked(ctx, ws_root / "b/Argo.toml",
                               "[package]\nname = \"same\"\nversion = \"0.2.0\"\n");

            const auto loaded = argo::build::load_workspace(ws_root);
            ctx.expect(!loaded.has_value(), "duplicate member name rejected");
        }
    }

    // 5. Standalone package without [workspace]
    {
        auto tmp = argo::test::TempDir::create("workspace_standalone");
        ctx.expect(tmp.has_value(), "TempDir created for standalone test");
        if (tmp) {
            write_file_checked(ctx, tmp->path() / "Argo.toml",
                               "[package]\nname = \"solo\"\nversion = \"0.1.0\"\n");
            const auto loaded = argo::build::load_workspace(tmp->path());
            ctx.expect(loaded.has_value() && !loaded->is_workspace && loaded->members.size() == 1 &&
                           loaded->members[0].name == "solo",
                       "standalone package loads cleanly");
        }
    }

    // 6. Workspace root `[profile.dev]` / `[profile.release]` inherited by members
    {
        auto tmp = argo::test::TempDir::create("workspace_profile_inherit");
        ctx.expect(tmp.has_value(), "TempDir created for profile inheritance test");
        if (tmp) {
            const auto ws_root = tmp->path();
            write_file_checked(ctx, ws_root / "Argo.toml",
                               "[workspace]\n"
                               "members = [\"crates/*\"]\n\n"
                               "[profile.dev]\n"
                               "opt_level = 1\n"
                               "debug = true\n"
                               "flags = [\"-Wdangling\"]\n");
            write_file_checked(ctx, ws_root / "crates/a/Argo.toml",
                               "[package]\nname = \"pkg-a\"\nversion = \"0.1.0\"\n");
            write_file_checked(ctx, ws_root / "crates/b/Argo.toml",
                               "[package]\nname = \"pkg-b\"\nversion = \"0.1.0\"\n\n"
                               "[profile.dev]\nopt_level = 0\n");

            const auto loaded = argo::build::load_workspace(ws_root);
            ctx.expect(loaded.has_value() && loaded->members.size() == 2,
                       "workspace with profiles loaded");
            if (loaded && loaded->members.size() == 2) {
                for (const auto& m : loaded->members) {
                    ctx.expect_eq(m.manifest.dev_profile.opt_level, 1,
                                  "member inherited workspace root dev opt_level");
                    ctx.expect(m.manifest.dev_profile.flags == std::vector<std::string>{"-Wdangling"},
                               "member inherited workspace root dev flags");
                    if (m.name == "pkg-b") {
                        ctx.expect(!m.manifest.warnings.empty(),
                                   "non-root member [profile.dev] emits warning");
                    } else {
                        ctx.expect(m.manifest.warnings.empty(),
                                   "member without [profile.dev] has no profile warning");
                    }
                }
            }
        }
    }

    // 7. Topological workspace member ordering (`app -> lib, ffi`, build-deps,
    //    default-members, `-p`, transitive deps, external deps ignored, cycle fallback)
    {
        auto tmp = argo::test::TempDir::create("workspace_topo_order");
        ctx.expect(tmp.has_value(), "TempDir created for topological order test");
        if (tmp) {
            const auto ws_root = tmp->path();
            write_file_checked(ctx, ws_root / "Argo.toml",
                               "[workspace]\n"
                               "members = [\"crates/*\"]\n"
                               "default-members = [\"crates/app\", \"crates/lib\", \"crates/ffi\"]\n");

            // `"app" < "ffi" < "lib" < "z-codegen"`, yet `app` depends on `lib`, `ffi`,
            // and build-depends on `z-codegen` (plus external deps outside workspace).
            write_file_checked(ctx, ws_root / "crates/app/Argo.toml",
                               "[package]\n"
                               "name = \"app\"\n"
                               "version = \"0.1.0\"\n"
                               "[dependencies]\n"
                               "lib = { path = \"../lib\" }\n"
                               "ffi = { path = \"../ffi\" }\n"
                               "ext-pkg = { path = \"../../../ext-pkg\" }\n"
                               "remote-git = { git = \"https://example.com/remote.git\" }\n"
                               "reg-dep = { version = \"^1.0\", registry = \"corp\" }\n"
                               "[build-dependencies]\n"
                               "z-codegen = { path = \"../z-codegen\" }\n");

            write_file_checked(ctx, ws_root / "crates/lib/Argo.toml",
                               "[package]\n"
                               "name = \"lib\"\n"
                               "version = \"0.1.0\"\n");

            write_file_checked(ctx, ws_root / "crates/ffi/Argo.toml",
                               "[package]\n"
                               "name = \"ffi\"\n"
                               "version = \"0.1.0\"\n");

            write_file_checked(ctx, ws_root / "crates/z-codegen/Argo.toml",
                               "[package]\n"
                               "name = \"z-codegen\"\n"
                               "version = \"0.1.0\"\n");

            const auto loaded = argo::build::load_workspace(ws_root);
            ctx.expect(loaded.has_value(), "topo workspace loads cleanly");
            if (loaded) {
                ctx.expect_eq(loaded->members.size(), std::size_t{4}, "4 workspace members");
                if (loaded->members.size() == 4) {
                    ctx.expect_eq(loaded->members[0].name, std::string("ffi"),
                                  "topo[0] == ffi (lexicographically first leaf)");
                    ctx.expect_eq(loaded->members[1].name, std::string("lib"),
                                  "topo[1] == lib");
                    ctx.expect_eq(loaded->members[2].name, std::string("z-codegen"),
                                  "topo[2] == z-codegen (build-dep before dependent)");
                    ctx.expect_eq(loaded->members[3].name, std::string("app"),
                                  "topo[3] == app (dependent last despite 'app' < 'ffi' < 'lib')");
                }

                // Default-members selection (`app`, `lib`, `ffi`) preserves topo order: ffi, lib, app
                const auto sel_def = argo::build::select_workspace_members(*loaded, ws_root);
                ctx.expect(sel_def.has_value() && sel_def->size() == 3 &&
                               (*sel_def)[0]->name == "ffi" && (*sel_def)[1]->name == "lib" &&
                               (*sel_def)[2]->name == "app",
                           "default-members preserves topological order ffi, lib, app");

                // `--workspace` preserves topo order: ffi, lib, z-codegen, app
                const auto sel_all =
                    argo::build::select_workspace_members(*loaded, ws_root, {}, true);
                ctx.expect(sel_all.has_value() && sel_all->size() == 4 &&
                               (*sel_all)[0]->name == "ffi" && (*sel_all)[1]->name == "lib" &&
                               (*sel_all)[2]->name == "z-codegen" && (*sel_all)[3]->name == "app",
                           "--workspace preserves topological order");

                // `-p app -p lib -p ffi` preserves topo order: ffi, lib, app
                const std::vector<std::string> req_pkgs{"app", "lib", "ffi"};
                const auto sel_p =
                    argo::build::select_workspace_members(*loaded, ws_root, req_pkgs, false);
                ctx.expect(sel_p.has_value() && sel_p->size() == 3 &&
                               (*sel_p)[0]->name == "ffi" && (*sel_p)[1]->name == "lib" &&
                               (*sel_p)[2]->name == "app",
                           "-p app -p lib -p ffi preserves topological order ffi, lib, app");
            }
        }
    }

    // 8. Direct `topo_sort_workspace_members` (name-matched local deps, self-edge ignored,
    //    git/registry deps ignored, and cycle fallback without dropping members)
    {
        argo::build::WorkspaceMember m_app;
        m_app.name = "a-app";
        m_app.root_dir = "/ws/a-app";
        {
            argo::manifest::Dependency d_self;
            d_self.name = "a-app";
            d_self.kind = argo::manifest::DependencyKind::Registry;
            m_app.manifest.dependencies.push_back(d_self);

            argo::manifest::Dependency d_mid;
            d_mid.name = "m-mid";
            d_mid.kind = argo::manifest::DependencyKind::Registry; // no git/registry -> matches sibling
            m_app.manifest.dependencies.push_back(d_mid);
        }

        argo::build::WorkspaceMember m_mid;
        m_mid.name = "m-mid";
        m_mid.root_dir = "/ws/m-mid";
        {
            argo::manifest::Dependency d_base;
            d_base.name = "z-base";
            d_base.kind = argo::manifest::DependencyKind::Path;
            d_base.path = "../z-base";
            m_mid.manifest.dependencies.push_back(d_base);
        }

        argo::build::WorkspaceMember m_base;
        m_base.name = "z-base";
        m_base.root_dir = "/ws/z-base";
        {
            // Explicit git / named-registry deps matching sibling names must NOT add workspace edges
            argo::manifest::Dependency d_git;
            d_git.name = "a-app";
            d_git.kind = argo::manifest::DependencyKind::Git;
            d_git.git_url = "https://example.com/a-app.git";
            m_base.manifest.dependencies.push_back(d_git);

            argo::manifest::Dependency d_reg;
            d_reg.name = "m-mid";
            d_reg.kind = argo::manifest::DependencyKind::Registry;
            d_reg.registry = "private";
            m_base.manifest.dependencies.push_back(d_reg);
        }

        const std::array<const argo::build::WorkspaceMember*, 3> chain_in = {&m_app, &m_mid,
                                                                             &m_base};
        const auto chain_out = argo::build::topo_sort_workspace_members(chain_in);
        ctx.expect_eq(chain_out.size(), std::size_t{3}, "chain topo sort keeps all 3 members");
        if (chain_out.size() == 3) {
            ctx.expect_eq(chain_out[0]->name, std::string("z-base"), "chain[0] == z-base");
            ctx.expect_eq(chain_out[1]->name, std::string("m-mid"), "chain[1] == m-mid");
            ctx.expect_eq(chain_out[2]->name, std::string("a-app"), "chain[2] == a-app");
        }

        // Cycle fallback: leaf `c-leaf` emitted first, then cyclic `{b-cyc, a-cyc}` appended alphabetically
        argo::build::WorkspaceMember cyc_a;
        cyc_a.name = "a-cyc";
        cyc_a.root_dir = "/ws/a-cyc";
        {
            argo::manifest::Dependency d;
            d.name = "b-cyc";
            d.kind = argo::manifest::DependencyKind::Path;
            d.path = "../b-cyc";
            cyc_a.manifest.dependencies.push_back(d);
        }

        argo::build::WorkspaceMember cyc_b;
        cyc_b.name = "b-cyc";
        cyc_b.root_dir = "/ws/b-cyc";
        {
            argo::manifest::Dependency d;
            d.name = "a-cyc";
            d.kind = argo::manifest::DependencyKind::Path;
            d.path = "../a-cyc";
            cyc_b.manifest.dependencies.push_back(d);
        }

        argo::build::WorkspaceMember cyc_leaf;
        cyc_leaf.name = "c-leaf";
        cyc_leaf.root_dir = "/ws/c-leaf";

        const std::array<const argo::build::WorkspaceMember*, 3> cyc_in = {&cyc_b, &cyc_a,
                                                                           &cyc_leaf};
        const auto cyc_out = argo::build::topo_sort_workspace_members(cyc_in);
        ctx.expect_eq(cyc_out.size(), std::size_t{3}, "cycle fallback drops zero members");
        if (cyc_out.size() == 3) {
            ctx.expect_eq(cyc_out[0]->name, std::string("c-leaf"),
                          "acyclic leaf emitted before cyclic members");
            ctx.expect_eq(cyc_out[1]->name, std::string("a-cyc"),
                          "remaining cyclic members appended alphabetically [1]");
            ctx.expect_eq(cyc_out[2]->name, std::string("b-cyc"),
                          "remaining cyclic members appended alphabetically [2]");
        }
    }

    // 9. Issue #10: `[lints] workspace = true` inheritance from `[workspace.lints]`
    {
        auto tmp = argo::test::TempDir::create("workspace_lints_inherit");
        ctx.expect(tmp.has_value(), "TempDir created for workspace lints inheritance test");
        if (tmp) {
            const auto ws_root = tmp->path();
            write_file_checked(ctx, ws_root / "Argo.toml",
                               "[workspace]\n"
                               "members = [\"crates/*\"]\n\n"
                               "[workspace.lints.cxx]\n"
                               "all = \"warn\"\n"
                               "conversion = \"deny\"\n"
                               "shadow = \"deny\"\n\n"
                               "[workspace.lints.clippy]\n"
                               "preset = \"recommended\"\n"
                               "checks = [\"modernize-use-nullptr\"]\n");
            write_file_checked(ctx, ws_root / "crates/inherited/Argo.toml",
                               "[package]\n"
                               "name = \"inherited\"\n"
                               "version = \"0.1.0\"\n\n"
                               "[lints]\n"
                               "workspace = true\n");
            write_file_checked(ctx, ws_root / "crates/overridden/Argo.toml",
                               "[package]\n"
                               "name = \"overridden\"\n"
                               "version = \"0.1.0\"\n\n"
                               "[lints]\n"
                               "workspace = true\n\n"
                               "[lints.cxx]\n"
                               "shadow = \"allow\"\n"
                               "dangling = \"deny\"\n\n"
                               "[lints.clippy]\n"
                               "preset = \"strict\"\n"
                               "checks = [\"readability-braces-around-statements\"]\n");
            write_file_checked(ctx, ws_root / "crates/plain/Argo.toml",
                               "[package]\n"
                               "name = \"plain\"\n"
                               "version = \"0.1.0\"\n");

            const auto loaded = argo::build::load_workspace(ws_root);
            ctx.expect(loaded.has_value(), "workspace with [workspace.lints] loads cleanly");
            if (loaded) {
                ctx.expect_eq(loaded->members.size(), std::size_t{3}, "3 lint workspace members");
                for (const auto& m : loaded->members) {
                    if (m.name == "inherited") {
                        ctx.expect(!m.manifest.lints.workspace,
                                   "inherited member workspace flag cleared");
                        ctx.expect_eq(m.manifest.lints.cxx.size(), std::size_t{3},
                                      "inherited member got all 3 cxx lints");
                        ctx.expect_eq(m.manifest.lints.cxx.at("conversion"), std::string("deny"),
                                      "inherited conversion = deny");
                        ctx.expect_eq(m.manifest.lints.cxx.at("shadow"), std::string("deny"),
                                      "inherited shadow = deny");
                        ctx.expect_eq(m.manifest.lints.clippy_preset, std::string("recommended"),
                                      "inherited clippy preset");
                        ctx.expect(m.manifest.lints.clippy_checks ==
                                       std::vector<std::string>{"modernize-use-nullptr"},
                                   "inherited clippy checks");
                    } else if (m.name == "overridden") {
                        ctx.expect(!m.manifest.lints.workspace,
                                   "overridden member workspace flag cleared");
                        ctx.expect_eq(m.manifest.lints.cxx.at("all"), std::string("warn"),
                                      "overridden member kept ws all = warn");
                        ctx.expect_eq(m.manifest.lints.cxx.at("shadow"), std::string("allow"),
                                      "overridden member changed shadow -> allow");
                        ctx.expect_eq(m.manifest.lints.cxx.at("dangling"), std::string("deny"),
                                      "overridden member added dangling = deny");
                        ctx.expect_eq(m.manifest.lints.clippy_preset, std::string("strict"),
                                      "overridden member clippy preset -> strict");
                        ctx.expect(
                            m.manifest.lints.clippy_checks ==
                                std::vector<std::string>{"modernize-use-nullptr",
                                                         "readability-braces-around-statements"},
                            "overridden member merged clippy checks");
                    } else if (m.name == "plain") {
                        ctx.expect(m.manifest.lints.cxx.empty() &&
                                       m.manifest.lints.clippy_preset.empty(),
                                   "member without [lints] does not inherit workspace lints");
                    }
                }
            }
        }

        // Error when member uses `[lints] workspace = true` without `[workspace.lints]`
        auto missing_tmp = argo::test::TempDir::create("workspace_lints_missing");
        ctx.expect(missing_tmp.has_value(), "TempDir created for missing workspace.lints test");
        if (missing_tmp) {
            const auto ws_root = missing_tmp->path();
            write_file_checked(ctx, ws_root / "Argo.toml",
                               "[workspace]\nmembers = [\"crates/a\"]\n");
            write_file_checked(ctx, ws_root / "crates/a/Argo.toml",
                               "[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                               "[lints]\nworkspace = true\n");
            const auto loaded = argo::build::load_workspace(ws_root);
            ctx.expect(!loaded.has_value(),
                       "load_workspace errors when [workspace.lints] is missing");
            if (!loaded) {
                ctx.expect(loaded.error().contains("[workspace.lints]"),
                           "error mentions missing [workspace.lints]");
            }
        }

        // Error when standalone package uses `[lints] workspace = true`
        auto solo_tmp = argo::test::TempDir::create("workspace_lints_solo");
        ctx.expect(solo_tmp.has_value(), "TempDir created for standalone lints.workspace test");
        if (solo_tmp) {
            write_file_checked(ctx, solo_tmp->path() / "Argo.toml",
                               "[package]\nname = \"solo\"\nversion = \"0.1.0\"\n"
                               "[lints]\nworkspace = true\n");
            const auto loaded = argo::build::load_workspace(solo_tmp->path());
            ctx.expect(!loaded.has_value(),
                       "standalone package with [lints] workspace = true fails load_workspace");
        }
    }

    // 10. Target-gated `[target.'cfg(...)'.*]` resolution in `load_workspace(dir, target_ctx)`
    {
        auto tmp = argo::test::TempDir::create("workspace_target_cfg");
        ctx.expect(tmp.has_value(), "TempDir created for workspace target cfg test");
        if (tmp) {
            const auto ws_root = tmp->path();
            write_file_checked(ctx, ws_root / "Argo.toml",
                               "[workspace]\n"
                               "members = [\"crates/*\"]\n\n"
                               "[target.'cfg(windows)'.profile.dev]\n"
                               "crt = \"static\"\n\n"
                               "[target.'cfg(unix)'.profile.dev]\n"
                               "flags = [\"-DUNIX_WS_FLAG=1\"]\n");
            write_file_checked(ctx, ws_root / "crates/win-dep/Argo.toml",
                               "[package]\nname = \"win-dep\"\nversion = \"0.1.0\"\n");
            write_file_checked(ctx, ws_root / "crates/app/Argo.toml",
                               "[package]\nname = \"app\"\nversion = \"0.1.0\"\n\n"
                               "[target.'cfg(windows)'.dependencies]\n"
                               "win-dep = { path = \"../win-dep\" }\n");

            const argo::manifest::TargetContext win_ctx{"windows", "x86_64", "msvc"};
            const auto win_ws = argo::build::load_workspace(ws_root, win_ctx);
            ctx.expect(win_ws.has_value() && win_ws->members.size() == 2,
                       "load_workspace with Windows TargetContext succeeds");
            if (win_ws && win_ws->members.size() == 2) {
                ctx.expect_eq(win_ws->members[0].name, std::string("win-dep"),
                              "Windows target dep orders win-dep before app");
                ctx.expect_eq(win_ws->members[1].name, std::string("app"), "app ordered after win-dep");
                ctx.expect_eq(win_ws->members[1].manifest.dev_profile.crt, std::string("static"),
                              "Windows target profile crt inherited by workspace members");
                ctx.expect(win_ws->members[1].manifest.dev_profile.flags.empty(),
                           "Unix target profile flags NOT applied for Windows context");
            }

            const argo::manifest::TargetContext lin_ctx{"linux", "x86_64", "clang"};
            const auto lin_ws = argo::build::load_workspace(ws_root, lin_ctx);
            ctx.expect(lin_ws.has_value() && lin_ws->members.size() == 2,
                       "load_workspace with Linux TargetContext succeeds");
            if (lin_ws && lin_ws->members.size() == 2) {
                ctx.expect_eq(lin_ws->members[0].name, std::string("app"),
                              "Linux context ignores Windows-only dep edge -> alphabetical order");
                ctx.expect(lin_ws->members[0].manifest.dev_profile.flags ==
                               std::vector<std::string>{"-DUNIX_WS_FLAG=1"},
                           "Linux target profile flags applied");
            }
        }
    }

    return ctx.summary();
}
