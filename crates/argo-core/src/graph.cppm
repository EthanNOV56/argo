export module argo.graph;

import std;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.graph`)
// Generic directed acyclic graph (DAG) topological sort & cycle detection.
// Reusable for both module-level dependency graphs (Slice 4) and package-level
// dependency graphs (Slice 6).
// ---------------------------------------------------------------------------

export namespace argo::graph {

struct Node {
    std::string id;
    // IDs of nodes that MUST be built BEFORE `id`.
    std::vector<std::string> deps;
};

// Computes a deterministic build order (dependencies appear before dependents)
// using Kahn's algorithm.
// Errors:
// - Duplicate node ID
// - Unknown dependency ID
// - Dependency cycle (reports a cycle path like `cycle detected: a -> b -> a`)
[[nodiscard]] std::expected<std::vector<std::string>, std::string>
topo_sort(std::span<const Node> nodes);

} // namespace argo::graph

// ---------------------------------------------------------------------------
// Module-private cycle finder (implemented) & Kahn's topo_sort (TODO)
// ---------------------------------------------------------------------------

namespace argo::graph {

// Finds one concrete cycle path in `deps_map` using 3-color DFS
// (0 = unvisited, 1 = on current recursion stack, 2 = completely explored).
[[nodiscard]] std::string
format_cycle_path(const std::map<std::string, std::vector<std::string>, std::less<>>& deps_map) {
    std::map<std::string, int, std::less<>> color;
    std::vector<std::string> stack;
    std::vector<std::string> cycle;

    auto dfs = [&](auto& self, const std::string& u) -> bool {
        color[u] = 1;
        stack.push_back(u);
        if (const auto it = deps_map.find(u); it != deps_map.end()) {
            for (const auto& dep : it->second) {
                const int c = color[dep];
                if (c == 1) {
                    const auto start = std::ranges::find(stack, dep);
                    cycle.assign(start, stack.end());
                    cycle.push_back(dep);
                    return true;
                }
                if (c == 0 && self(self, dep)) {
                    return true;
                }
            }
        }
        stack.pop_back();
        color[u] = 2;
        return false;
    };

    for (const auto& [id, _] : deps_map) {
        if (color[id] == 0 && dfs(dfs, id)) {
            break;
        }
    }

    if (cycle.empty()) {
        return "dependency cycle detected";
    }
    return "cycle detected: " + (cycle | std::views::join_with(std::string_view{" -> "}) |
                                 std::ranges::to<std::string>());
}

std::expected<std::vector<std::string>, std::string> topo_sort(std::span<const Node> nodes) {
    std::map<std::string, std::vector<std::string>, std::less<>> deps_map;
    std::map<std::string, std::vector<std::string>, std::less<>> dependents;
    std::map<std::string, std::size_t, std::less<>> in_degree;
    for (const auto& node : nodes) {
        if (in_degree.contains(node.id)) {
            return std::unexpected(std::format("duplicate node '{}'", node.id));
        }
        in_degree.emplace(node.id, 0);
        deps_map.emplace(node.id, std::vector<std::string>{});
        dependents.emplace(node.id, std::vector<std::string>{});
    }

    for (const auto& node : nodes) {
        std::set<std::string_view> seen_deps;
        for (const auto& dep : node.deps) {
            if (!in_degree.contains(dep)) {
                return std::unexpected(
                    std::format("node '{}' depends on unknown node '{}'", node.id, dep));
            }
            if (!seen_deps.insert(dep).second) {
                continue;
            }
            deps_map[node.id].push_back(dep);
            dependents[dep].push_back(node.id);
            ++in_degree[node.id];
        }
    }

    std::set<std::string> ready;
    for (const auto& [id, deg] : in_degree) {
        if (deg == 0) {
            ready.insert(id);
        }
    }

    std::vector<std::string> order;
    order.reserve(nodes.size());
    while (!ready.empty()) {
        const auto first = ready.begin();
        std::string u = *first;
        ready.erase(first);
        for (const auto& v : dependents[u]) {
            if (--in_degree[v] == 0) {
                ready.insert(v);
            }
        }
        order.push_back(std::move(u));
    }

    if (order.size() != nodes.size()) {
        return std::unexpected(format_cycle_path(deps_map));
    }

    return order;
}

} // namespace argo::graph
