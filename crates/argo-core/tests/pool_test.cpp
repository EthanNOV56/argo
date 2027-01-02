import std;
import argo.pool;
import argo.test;

namespace {

using argo::pool::Task;

void test_default_job_count(argo::test::Context& ctx) {
    ctx.expect(argo::pool::default_job_count() >= 1, "default_job_count is at least 1");
}

void test_empty_and_validation_errors(argo::test::Context& ctx) {
    // Empty DAG succeeds immediately.
    const std::vector<Task> empty;
    const auto ok_empty = argo::pool::run_dag_parallel(empty, 4);
    ctx.expect(ok_empty.has_value(), "empty task list succeeds");

    // Zero jobs is rejected.
    const auto zero_jobs = argo::pool::run_dag_parallel(empty, 0);
    ctx.expect(!zero_jobs.has_value(), "max_jobs == 0 is rejected");

    // Cycle is caught before any task executes.
    std::atomic<int> ran{0};
    const std::vector<Task> cyclic = {
        Task{.id = "a",
             .deps = {"b"},
             .work = [&]() -> std::expected<void, std::string> {
                 ++ran;
                 return {};
             }},
        Task{.id = "b",
             .deps = {"a"},
             .work = [&]() -> std::expected<void, std::string> {
                 ++ran;
                 return {};
             }},
    };
    const auto cyc_res = argo::pool::run_dag_parallel(cyclic, 2);
    ctx.expect(!cyc_res.has_value(), "cycle is rejected");
    if (!cyc_res) {
        ctx.expect(cyc_res.error().contains("cycle"), "cycle error mentions cycle");
    }
    ctx.expect_eq(ran.load(), 0, "no task runs when DAG has a cycle");

    // Unknown dependency is caught before any task executes.
    const std::vector<Task> bad_dep = {
        Task{.id = "a",
             .deps = {"missing"},
             .work = [&]() -> std::expected<void, std::string> {
                 ++ran;
                 return {};
             }},
    };
    const auto bad_res = argo::pool::run_dag_parallel(bad_dep, 2);
    ctx.expect(!bad_res.has_value(), "unknown dependency is rejected");
    ctx.expect_eq(ran.load(), 0, "no task runs when dependency is unknown");
}

void test_diamond_dependency_order(argo::test::Context& ctx) {
    // Diamond DAG:
    //       a
    //      / \
    //     b   c
    //      \ /
    //       d
    std::mutex order_mtx;
    std::vector<std::string> finished;

    auto make_task = [&](std::string id, std::vector<std::string> deps) {
        return Task{
            .id = id,
            .deps = std::move(deps),
            .work = [&, id]() -> std::expected<void, std::string> {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                std::scoped_lock lock(order_mtx);
                finished.push_back(id);
                return {};
            },
        };
    };

    const std::vector<Task> tasks = {
        make_task("d", {"b", "c"}),
        make_task("b", {"a"}),
        make_task("c", {"a"}),
        make_task("a", {}),
    };

    const auto res = argo::pool::run_dag_parallel(tasks, 4);
    ctx.expect(res.has_value(), "diamond DAG succeeds");
    ctx.expect_eq(finished.size(), std::size_t{4}, "all 4 tasks executed");
    if (finished.size() == 4) {
        ctx.expect_eq(finished.front(), std::string{"a"}, "'a' finishes first");
        ctx.expect_eq(finished.back(), std::string{"d"}, "'d' finishes last");
    }
}

void test_real_parallel_execution(argo::test::Context& ctx) {
    // Two independent tasks synchronize on a `std::latch(2)`.
    // They can ONLY pass the latch if BOTH tasks are actively running concurrently!
    // (To avoid hanging forever on broken single-threaded code, we use a timed
    // condition variable instead of an unbounded latch wait.)
    std::mutex mtx;
    std::condition_variable cv;
    int arrived = 0;
    bool overlapped = false;

    auto make_barrier_task = [&](std::string id) {
        return Task{
            .id = std::move(id),
            .deps = {},
            .work = [&]() -> std::expected<void, std::string> {
                std::unique_lock lock(mtx);
                ++arrived;
                if (arrived >= 2) {
                    overlapped = true;
                    cv.notify_all();
                } else {
                    cv.wait_for(lock, std::chrono::milliseconds(500), [&] { return arrived >= 2; });
                }
                return {};
            },
        };
    };

    const std::vector<Task> tasks = {
        make_barrier_task("t1"),
        make_barrier_task("t2"),
    };

    const auto res = argo::pool::run_dag_parallel(tasks, 2);
    ctx.expect(res.has_value(), "parallel tasks succeed");
    ctx.expect(overlapped, "two independent tasks execute concurrently with max_jobs=2");
}

void test_single_threaded_respects_max_jobs_one(argo::test::Context& ctx) {
    std::atomic<int> active{0};
    std::atomic<int> max_seen{0};
    std::atomic<int> completed{0};

    auto make_task = [&](std::string id) {
        return Task{
            .id = std::move(id),
            .deps = {},
            .work = [&]() -> std::expected<void, std::string> {
                const int cur = ++active;
                int prev = max_seen.load();
                while (cur > prev && !max_seen.compare_exchange_weak(prev, cur)) {
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                --active;
                ++completed;
                return {};
            },
        };
    };

    const std::vector<Task> tasks = {
        make_task("t1"),
        make_task("t2"),
        make_task("t3"),
        make_task("t4"),
    };

    const auto res = argo::pool::run_dag_parallel(tasks, 1);
    ctx.expect(res.has_value(), "max_jobs=1 succeeds");
    ctx.expect_eq(completed.load(), 4, "all 4 tasks ran under max_jobs=1");
    ctx.expect_eq(max_seen.load(), 1, "at most 1 task ran at a time under max_jobs=1");
}

void test_fail_fast_skips_downstream_tasks(argo::test::Context& ctx) {
    std::atomic<bool> downstream_ran{false};
    std::atomic<bool> queued_later_ran{false};

    const std::vector<Task> tasks = {
        Task{
            .id = "fail_root",
            .deps = {},
            .work = []() -> std::expected<void, std::string> {
                return std::unexpected("compile error in root");
            },
        },
        Task{
            .id = "downstream",
            .deps = {"fail_root"},
            .work = [&]() -> std::expected<void, std::string> {
                downstream_ran = true;
                return {};
            },
        },
        Task{
            .id = "queued_after_fail",
            .deps = {},
            .work = [&]() -> std::expected<void, std::string> {
                queued_later_ran = true;
                return {};
            },
        },
    };

    // With max_jobs=1, `fail_root` runs first and fails, so neither `downstream`
    // nor `queued_after_fail` should ever be dispatched!
    const auto res = argo::pool::run_dag_parallel(tasks, 1);
    ctx.expect(!res.has_value(), "failing task causes run_dag_parallel to fail");
    if (!res) {
        ctx.expect(res.error().contains("compile error in root"), "propagates task error message");
    }
    ctx.expect(!downstream_ran.load(), "downstream task does not run after upstream failure");
    ctx.expect(!queued_later_ran.load(), "unstarted queued task is skipped on fail-fast");
}

void test_duplicate_deps_and_throwing_task(argo::test::Context& ctx) {
    // Duplicate deps in a single task should only count once for in-degree.
    std::atomic<int> count{0};
    const std::vector<Task> dup_deps = {
        Task{.id = "a",
             .deps = {},
             .work = [&]() -> std::expected<void, std::string> {
                 ++count;
                 return {};
             }},
        Task{.id = "b",
             .deps = {"a", "a"},
             .work = [&]() -> std::expected<void, std::string> {
                 ++count;
                 return {};
             }},
    };
    const auto dup_res = argo::pool::run_dag_parallel(dup_deps, 2);
    ctx.expect(dup_res.has_value(), "duplicate deps on a task do not deadlock");
    ctx.expect_eq(count.load(), 2, "both tasks ran with deduplicated deps");

    // A task that throws an exception is converted into an error cleanly.
    const std::vector<Task> throwing = {
        Task{.id = "boom",
             .deps = {},
             .work = []() -> std::expected<void, std::string> {
                 throw std::runtime_error("unexpected boom");
             }},
    };
    const auto throw_res = argo::pool::run_dag_parallel(throwing, 2);
    ctx.expect(!throw_res.has_value(), "throwing task returns error instead of terminating");
    if (!throw_res) {
        ctx.expect(throw_res.error().contains("unexpected boom"), "exception message preserved");
    }
}

void test_critical_path_priority_order(argo::test::Context& ctx) {
    // Declare a standalone leaf task (`short`, height=1) BEFORE a depth-3 chain
    // (`deep_a -> deep_b -> deep_c`, heights 3, 2, 1). Under `max_jobs=1`,
    // critical-path-first scheduling MUST dispatch `deep_a` and `deep_b` before `short`!
    std::vector<std::string> order;
    auto make_task = [&](std::string id, std::vector<std::string> deps) {
        return Task{
            .id = id,
            .deps = std::move(deps),
            .work = [&order, id]() -> std::expected<void, std::string> {
                order.push_back(id);
                return {};
            },
        };
    };

    const std::vector<Task> tasks = {
        make_task("short", {}),
        make_task("deep_a", {}),
        make_task("deep_b", {"deep_a"}),
        make_task("deep_c", {"deep_b"}),
    };
    const auto res = argo::pool::run_dag_parallel(tasks, 1);
    ctx.expect(res.has_value(), "critical-path DAG succeeds");
    ctx.expect_eq(order.size(), std::size_t{4}, "all 4 tasks ran");
    if (order.size() == 4) {
        ctx.expect_eq(order[0], std::string("deep_a"), "height=3 root runs first");
        ctx.expect_eq(order[1], std::string("deep_b"), "height=2 child runs second");
        ctx.expect_eq(order[2], std::string("short"), "height=1 tie breaks by smaller index");
        ctx.expect_eq(order[3], std::string("deep_c"), "height=1 chain tail runs last");
    }
}

} // namespace

int main() {
    argo::test::Context ctx;
    test_default_job_count(ctx);
    test_empty_and_validation_errors(ctx);
    test_diamond_dependency_order(ctx);
    test_real_parallel_execution(ctx);
    test_single_threaded_respects_max_jobs_one(ctx);
    test_fail_fast_skips_downstream_tasks(ctx);
    test_duplicate_deps_and_throwing_task(ctx);
    test_critical_path_priority_order(ctx);
    return ctx.summary();
}
