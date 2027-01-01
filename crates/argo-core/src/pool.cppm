export module argo.pool;

import std;
import argo.graph;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.pool`)
// Multithreaded DAG task scheduler powered by C++20/23 `std::jthread`.
// ---------------------------------------------------------------------------

export namespace argo::pool {

struct Task {
    std::string id;
    // IDs of tasks that MUST complete successfully BEFORE `id` starts.
    std::vector<std::string> deps;
    // Callable executed on a worker thread. Returns an error message on failure.
    std::function<std::expected<void, std::string>()> work;
};

// Returns the default concurrency level (`hardware_concurrency`, fallback 4).
[[nodiscard]] std::size_t default_job_count() noexcept;

// Executes a DAG of tasks across up to `max_jobs` worker threads.
// Guarantees:
// - Rejects `max_jobs == 0`.
// - Empty `tasks` succeeds immediately without spawning threads.
// - Validates the DAG via `argo::graph::topo_sort` (duplicate IDs, unknown deps,
//   and cycles are rejected BEFORE any task executes).
// - A task runs only after all of its `deps` have succeeded.
// - Fail-fast: on the first task failure, stops dispatching new tasks, waits for
//   in-flight tasks to finish cleanly, and returns the first error.
[[nodiscard]] std::expected<void, std::string> run_dag_parallel(std::span<const Task> tasks,
                                                                std::size_t max_jobs);

} // namespace argo::pool

// ---------------------------------------------------------------------------
// Module-private helpers (implemented) & parallel scheduler (TODO)
// ---------------------------------------------------------------------------

namespace argo::pool {

std::size_t default_job_count() noexcept {
    const unsigned int hw = std::thread::hardware_concurrency();
    return hw == 0 ? 4U : static_cast<std::size_t>(hw);
}

// Safely invokes a task's work callback, translating any unexpected exception
// into an error so it never escapes a worker thread (which would call `std::terminate`).
[[nodiscard]] std::expected<void, std::string> invoke_task(const Task& task) {
    if (!task.work) {
        return {};
    }
    try {
        return task.work();
    } catch (const std::exception& e) {
        return std::unexpected(std::format("task '{}' threw exception: {}", task.id, e.what()));
    } catch (...) {
        return std::unexpected(std::format("task '{}' threw unknown exception", task.id));
    }
}

struct IndexedDag {
    // `dependents[u]` lists indices of tasks waiting on task `u`.
    std::vector<std::vector<std::size_t>> dependents;
    // `in_degree[v]` is the number of unfinished unique dependencies of task `v`.
    std::vector<std::size_t> in_degree;
    // `height[u]` is the longest chain length starting at `u` (1 for sinks).
    // Tasks with larger `height` lie on deeper critical paths and are scheduled first.
    std::vector<std::size_t> height;
    // Indices of tasks whose initial `in_degree == 0`.
    std::vector<std::size_t> initial_ready;
};

// Validates `tasks` via `argo::graph::topo_sort` and converts string IDs into
// compact `0 .. n-1` indices for lock-light worker scheduling.
[[nodiscard]] std::expected<IndexedDag, std::string>
build_indexed_dag(std::span<const Task> tasks) {
    std::vector<argo::graph::Node> nodes;
    nodes.reserve(tasks.size());
    for (const auto& task : tasks) {
        nodes.push_back(argo::graph::Node{.id = task.id, .deps = task.deps});
    }
    const auto order = argo::graph::topo_sort(nodes);
    if (!order) {
        return std::unexpected(order.error());
    }

    const std::size_t n = tasks.size();
    std::map<std::string_view, std::size_t> id_to_idx;
    for (std::size_t i = 0; i < n; ++i) {
        id_to_idx.emplace(tasks[i].id, i);
    }

    IndexedDag dag;
    dag.dependents.resize(n);
    dag.in_degree.assign(n, 0);
    dag.height.assign(n, 1);

    for (std::size_t i = 0; i < n; ++i) {
        std::set<std::size_t> seen_deps;
        for (const auto& dep_id : tasks[i].deps) {
            const std::size_t dep_idx = id_to_idx.at(dep_id);
            if (!seen_deps.insert(dep_idx).second) {
                continue;
            }
            dag.dependents[dep_idx].push_back(i);
            ++dag.in_degree[i];
        }
        if (dag.in_degree[i] == 0) {
            dag.initial_ready.push_back(i);
        }
    }

    // Bottom-up dynamic programming over reverse topological order computes the
    // exact critical-path height `height[u] = 1 + max(height[v] for v in dependents[u])`.
    for (const auto& id : *order | std::views::reverse) {
        const std::size_t u = id_to_idx.at(id);
        std::size_t max_child = 0;
        for (const std::size_t v : dag.dependents[u]) {
            max_child = std::max(max_child, dag.height[v]);
        }
        dag.height[u] = 1 + max_child;
    }
    return dag;
}

std::expected<void, std::string> run_dag_parallel(std::span<const Task> tasks,
                                                  std::size_t max_jobs) {
    if (max_jobs == 0) {
        return std::unexpected("max_jobs must be at least 1");
    }
    if (tasks.empty()) {
        return {};
    }

    auto dag = build_indexed_dag(tasks);
    if (!dag) {
        return std::unexpected(dag.error());
    }

    // Max-heap prioritizing deeper critical-path tasks (`height[u]` descending),
    // breaking ties by smaller task index for deterministic `-j 1` execution order.
    struct ReadyCompare {
        const std::vector<std::size_t>* heights = nullptr;
        [[nodiscard]] bool operator()(std::size_t a, std::size_t b) const noexcept {
            const std::size_t ha = (*heights)[a];
            const std::size_t hb = (*heights)[b];
            if (ha != hb) {
                return ha < hb;
            }
            return a > b;
        }
    };

    std::mutex mtx;
    std::condition_variable cv;
    std::priority_queue<std::size_t, std::vector<std::size_t>, ReadyCompare> ready(
        ReadyCompare{&dag->height});
    for (const std::size_t idx : dag->initial_ready) {
        ready.push(idx);
    }
    std::vector<std::size_t> in_degree = std::move(dag->in_degree);
    std::size_t remaining = tasks.size();
    bool failed = false;
    std::string first_error;

    auto worker_loop = [&] {
        while (true) {
            std::size_t idx = 0;
            {
                std::unique_lock lock(mtx);
                cv.wait(lock, [&] { return failed || !ready.empty() || remaining == 0; });
                if (failed || remaining == 0) {
                    break;
                }
                idx = ready.top();
                ready.pop();
            }

            auto res = invoke_task(tasks[idx]);

            {
                std::scoped_lock lock(mtx);
                if (!res) {
                    if (!failed) {
                        failed = true;
                        first_error = std::move(res.error());
                    }
                    cv.notify_all();
                    break;
                }
                if (failed) {
                    break;
                }
                --remaining;
                if (remaining == 0) {
                    cv.notify_all();
                    break;
                }
                for (const std::size_t dep_idx : dag->dependents[idx]) {
                    if (--in_degree[dep_idx] == 0) {
                        ready.push(dep_idx);
                        cv.notify_one();
                    }
                }
            }
        }
    };

    {
        const std::size_t worker_count = std::min(max_jobs, tasks.size());
        std::vector<std::jthread> workers;
        workers.reserve(worker_count);
        for (std::size_t i = 0; i < worker_count; ++i) {
            workers.emplace_back(worker_loop);
        }
    }

    if (failed) {
        return std::unexpected(std::move(first_error));
    }
    return {};
}

} // namespace argo::pool
