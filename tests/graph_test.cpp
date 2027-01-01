import std;
import argo.test;
import argo.graph;

namespace {

[[nodiscard]] std::size_t index_of(const std::vector<std::string>& order, std::string_view target) {
    const auto it = std::ranges::find(order, target);
    return static_cast<std::size_t>(std::distance(order.begin(), it));
}

} // namespace

int main() {
    argo::test::Context ctx;
    using argo::graph::Node;
    using argo::graph::topo_sort;

    // 1. Empty graph
    {
        const std::vector<Node> empty;
        const auto res = topo_sort(empty);
        ctx.expect(res.has_value() && res->empty(), "empty graph sorts to empty list");
    }

    // 2. Diamond DAG + duplicate dependency edge handling
    //    d -> {b, c}, b -> {a, a}, c -> {a}, a -> {}
    {
        const std::vector<Node> nodes = {
            {"d", {"b", "c"}},
            {"b", {"a", "a"}}, // duplicate edge must not inflate in_degree!
            {"c", {"a"}},
            {"a", {}},
        };
        const auto res = topo_sort(nodes);
        ctx.expect(res.has_value(), "diamond DAG sorts cleanly");
        if (res) {
            ctx.expect_eq(res->size(), std::size_t{4}, "all 4 nodes present");
            ctx.expect_eq((*res)[0], std::string("a"), "root dependency 'a' comes first");
            ctx.expect_eq((*res)[1], std::string("b"), "deterministic tie-break: 'b' before 'c'");
            ctx.expect_eq((*res)[2], std::string("c"), "'c' comes third");
            ctx.expect_eq((*res)[3], std::string("d"), "final dependent 'd' comes last");
        }
    }

    // 3. Realistic argo self-hosting module DAG
    {
        const std::vector<Node> argo_mods = {
            {"argo.build", {"argo.fs", "argo.manifest", "argo.process", "argo.toolchain"}},
            {"argo.cli", {"argo.cmd.scaffold", "argo.toolchain"}},
            {"argo.cmd.scaffold", {"argo.fs"}},
            {"argo.fs", {}},
            {"argo.manifest", {"argo.fs", "argo.toml"}},
            {"argo.process", {}},
            {"argo.toolchain", {"argo.fs", "argo.process"}},
            {"argo.toml", {}},
        };
        const auto res = topo_sort(argo_mods);
        ctx.expect(res.has_value(), "argo module DAG sorts cleanly");
        if (res) {
            ctx.expect_eq(res->size(), argo_mods.size(), "all argo modules present");
            for (const auto& node : argo_mods) {
                const auto node_pos = index_of(*res, node.id);
                for (const auto& dep : node.deps) {
                    ctx.expect(index_of(*res, dep) < node_pos,
                               std::format("'{}' must precede '{}'", dep, node.id));
                }
            }
        }
    }

    // 4. Error cases: duplicate node, unknown dep, self-cycle, 3-node cycle
    {
        const std::vector<Node> dup = {{"a", {}}, {"a", {}}};
        const auto res = topo_sort(dup);
        ctx.expect(!res.has_value(), "duplicate node is rejected");
    }
    {
        const std::vector<Node> missing = {{"app", {"ghost"}}};
        const auto res = topo_sort(missing);
        ctx.expect(!res.has_value(), "unknown dependency is rejected");
        if (!res) {
            ctx.expect(res.error().contains("ghost"), "error mentions unknown node name");
        }
    }
    {
        const std::vector<Node> self_loop = {{"a", {"a"}}};
        const auto res = topo_sort(self_loop);
        ctx.expect(!res.has_value(), "self-dependency cycle is rejected");
        if (!res) {
            ctx.expect(res.error().contains("a -> a"), "self-cycle error shows 'a -> a'");
        }
    }
    {
        const std::vector<Node> cycle = {
            {"entry", {"a"}},
            {"a", {"b"}},
            {"b", {"c"}},
            {"c", {"a"}},
        };
        const auto res = topo_sort(cycle);
        ctx.expect(!res.has_value(), "3-node dependency cycle is rejected");
        if (!res) {
            ctx.expect(res.error().contains("cycle"), "error mentions cycle");
            ctx.expect(res.error().contains("->"), "error includes cycle path arrows");
        }
    }

    return ctx.summary();
}
