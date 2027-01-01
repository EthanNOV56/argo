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

                // Selection 3: --workspace -> all 3 members
                const auto sel_all =
                    argo::build::select_workspace_members(*loaded, ws_root, {}, true);
                ctx.expect(sel_all.has_value() && sel_all->size() == 3,
                           "--workspace selects all 3 members");

                // Selection 4: -p bench-helper -p core-lib
                const std::vector<std::string> req_pkgs{"bench-helper", "core-lib"};
                const auto sel_p =
                    argo::build::select_workspace_members(*loaded, ws_root, req_pkgs, false);
                ctx.expect(sel_p.has_value() && sel_p->size() == 2 &&
                               (*sel_p)[0]->name == "bench-helper" &&
                               (*sel_p)[1]->name == "core-lib",
                           "-p selects requested packages");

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

    return ctx.summary();
}
