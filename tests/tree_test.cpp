import std;
import argo.test;
import argo.manifest;
import argo.build.plan;
import argo.build.tree;

namespace {

argo::build::ResolvedPackage make_pkg(std::string name, std::string version, std::string dir,
                                      std::vector<std::string> deps) {
    argo::manifest::Manifest manifest;
    manifest.package = argo::manifest::Package{name, std::move(version), "23"};
    return argo::build::ResolvedPackage{std::move(name), std::filesystem::path(std::move(dir)),
                                        std::move(manifest), std::move(deps)};
}

} // namespace

int main() {
    argo::test::Context ctx;

    // 1. Empty graph renders empty string
    {
        const std::vector<argo::build::ResolvedPackage> empty;
        ctx.expect_eq(argo::build::render_package_tree(empty), std::string(""),
                      "empty package graph renders empty string");
    }

    // 2. Diamond package graph with repeated subtree `(*)` and deterministic ordering
    {
        // Topological order: base, shared, alpha, beta, app (root last).
        // Intentionally pass unsorted dep_names {"beta", "alpha"} to verify sorting.
        const std::vector<argo::build::ResolvedPackage> graph = {
            make_pkg("base", "0.1.0", "/ws/base", {}),
            make_pkg("shared", "0.2.0", "/ws/shared", {"base"}),
            make_pkg("alpha", "0.3.0", "/ws/alpha", {"shared"}),
            make_pkg("beta", "0.4.0", "/ws/beta", {"shared", "base"}),
            make_pkg("app", "1.0.0", "/ws/app", {"beta", "alpha"}),
        };

        const std::string rendered = argo::build::render_package_tree(graph);
        const std::string expected = "app v1.0.0 (/ws/app)\n"
                                     "├── alpha v0.3.0 (/ws/alpha)\n"
                                     "│   └── shared v0.2.0 (/ws/shared)\n"
                                     "│       └── base v0.1.0 (/ws/base)\n"
                                     "└── beta v0.4.0 (/ws/beta)\n"
                                     "    ├── base v0.1.0 (/ws/base)\n"
                                     "    └── shared v0.2.0 (/ws/shared) (*)\n";
        ctx.expect_eq(rendered, expected,
                      "diamond package tree renders sorted connectors and (*) on repeated subtree");

        // Depth limit 0: root only
        const auto depth0 = argo::build::render_package_tree(
            graph, argo::build::TreeOptions{.max_depth = std::size_t{0}});
        ctx.expect_eq(depth0, std::string("app v1.0.0 (/ws/app)\n"), "max_depth=0 prints root");

        // Depth limit 1: root + direct children
        const auto depth1 = argo::build::render_package_tree(
            graph, argo::build::TreeOptions{.max_depth = std::size_t{1}});
        const std::string expected_d1 = "app v1.0.0 (/ws/app)\n"
                                        "├── alpha v0.3.0 (/ws/alpha)\n"
                                        "└── beta v0.4.0 (/ws/beta)\n";
        ctx.expect_eq(depth1, expected_d1, "max_depth=1 limits to direct dependencies");
    }

    // 3. C++23 module import DAG (`argo tree --modules`): std, external, local & partitions
    {
        const std::vector<argo::build::ResolvedPackage> graph = {
            make_pkg("dep", "0.1.0", "/ws/dep", {}),
            make_pkg("app", "0.2.0", "/ws/app", {"dep"}),
        };

        argo::build::PackagePlan dep_plan;
        dep_plan.ordered_modules = {
            argo::build::ModuleUnit{"dep.util", "/ws/dep/src/util.cppm", {"std"}},
        };

        argo::build::PackagePlan app_plan;
        app_plan.ordered_modules = {
            argo::build::ModuleUnit{"app.core:part", "/ws/app/src/part.cppm", {"std"}},
            argo::build::ModuleUnit{
                "app.core", "/ws/app/src/core.cppm", {"std", "dep.util", "app.core:part"}},
            argo::build::ModuleUnit{"app.extra", "/ws/app/src/extra.cppm", {"app.core"}},
        };
        app_plan.sources = {
            argo::build::SourceUnit{"/ws/app/src/main.cpp", {"std", "app.core"}},
        };
        app_plan.has_main = true;

        const std::vector<argo::build::PackagePlan> plans = {dep_plan, app_plan};
        const std::string mod_tree = argo::build::render_module_tree(
            graph, plans, argo::build::TreeOptions{.max_depth = std::nullopt, .modules = true});

        const std::string expected_mod = "app v0.2.0\n"
                                         "├── src/main.cpp\n"
                                         "│   ├── app.core\n"
                                         "│   │   ├── app.core:part\n"
                                         "│   │   │   └── std\n"
                                         "│   │   ├── dep.util (dep)\n"
                                         "│   │   │   └── std\n"
                                         "│   │   └── std\n"
                                         "│   └── std\n"
                                         "└── app.extra\n"
                                         "    └── app.core (*)\n";
        ctx.expect_eq(mod_tree, expected_mod,
                      "module tree renders entrypoints, partitions, external owners, std, and (*)");

        // Depth limit 2 on module tree
        const std::string mod_d2 = argo::build::render_module_tree(
            graph, plans, argo::build::TreeOptions{.max_depth = std::size_t{2}, .modules = true});
        const std::string expected_d2 = "app v0.2.0\n"
                                        "├── src/main.cpp\n"
                                        "│   ├── app.core\n"
                                        "│   └── std\n"
                                        "└── app.extra\n"
                                        "    └── app.core\n";
        ctx.expect_eq(mod_d2, expected_d2, "module tree respects max_depth=2");
    }

    return ctx.summary();
}
