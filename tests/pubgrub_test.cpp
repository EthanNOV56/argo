import std;
import argo.test;
import argo.semver;
import argo.pubgrub;

namespace {

using argo::pubgrub::Dependency;
using argo::pubgrub::DependencyProvider;
using argo::pubgrub::PackageSummary;
using argo::pubgrub::Resolution;
using argo::pubgrub::solve_pubgrub;
using argo::semver::parse_version;
using argo::semver::parse_version_req;
using argo::semver::Version;
using argo::semver::VersionSet;

[[nodiscard]] Version ver(std::string_view s) {
    auto res = parse_version(s);
    if (!res) {
        std::abort();
    }
    return *res;
}

[[nodiscard]] VersionSet req(std::string_view s) {
    auto res = parse_version_req(s);
    if (!res) {
        std::abort();
    }
    return res->to_version_set();
}

// In-memory dependency registry for deterministic unit tests and randomized oracle checks.
class MemoryProvider final : public DependencyProvider {
  public:
    void add_version(std::string pkg, Version v, std::vector<Dependency> deps = {},
                     bool yanked = false) {
        auto& list = versions_[pkg];
        bool exists = false;
        for (auto& s : list) {
            if (s.version == v) {
                s.yanked = yanked;
                exists = true;
                break;
            }
        }
        if (!exists) {
            list.push_back(PackageSummary{v, yanked});
        }
        deps_[std::make_pair(std::move(pkg), std::move(v))] = std::move(deps);
    }

    void fail_package(std::string pkg, std::string err) {
        errors_.emplace(std::move(pkg), std::move(err));
    }

    [[nodiscard]] std::expected<std::vector<PackageSummary>, std::string>
    list_versions(std::string_view package) override {
        ++list_calls;
        if (const auto it = errors_.find(package); it != errors_.end()) {
            return std::unexpected(it->second);
        }
        if (const auto it = versions_.find(package); it != versions_.end()) {
            return it->second;
        }
        return std::vector<PackageSummary>{};
    }

    [[nodiscard]] std::expected<std::vector<Dependency>, std::string>
    dependencies(std::string_view package, const Version& version) override {
        ++dep_calls;
        if (const auto it = errors_.find(package); it != errors_.end()) {
            return std::unexpected(it->second);
        }
        const auto key = std::make_pair(std::string(package), version);
        if (const auto it = deps_.find(key); it != deps_.end()) {
            return it->second;
        }
        return std::vector<Dependency>{};
    }

    std::size_t list_calls = 0;
    std::size_t dep_calls = 0;

    std::map<std::string, std::vector<PackageSummary>, std::less<>> versions_;
    std::map<std::pair<std::string, Version>, std::vector<Dependency>> deps_;
    std::map<std::string, std::string, std::less<>> errors_;
};

// ---------------------------------------------------------------------------
// Independent Brute-Force Backtracking Reference Oracle
// Completely independent of PubGrub: searches over reachable packages and
// eligible versions via recursive DFS, verifying SAT/UNSAT equivalence.
// ---------------------------------------------------------------------------

[[nodiscard]] bool brute_force_dfs(const MemoryProvider& provider,
                                   const std::map<std::string, Version, std::less<>>& locked_hints,
                                   std::map<std::string, Version, std::less<>>& chosen) {
    // Verify all dependencies of already-chosen packages, and find first undecided required dep.
    std::optional<std::string> next_pkg;
    for (const auto& [pkg, v] : chosen) {
        const auto it = provider.deps_.find(std::make_pair(pkg, v));
        if (it == provider.deps_.end()) {
            continue;
        }
        for (const auto& dep : it->second) {
            if (const auto cit = chosen.find(dep.package); cit != chosen.end()) {
                if (!dep.range.contains(cit->second)) {
                    return false;
                }
            } else if (!next_pkg.has_value()) {
                next_pkg = dep.package;
            }
        }
    }

    if (!next_pkg.has_value()) {
        return true; // All reachable dependencies are chosen and satisfied!
    }

    const auto vit = provider.versions_.find(*next_pkg);
    if (vit == provider.versions_.end()) {
        return false;
    }

    const auto lock_it = locked_hints.find(*next_pkg);
    for (const auto& summary : vit->second) {
        const bool is_locked =
            (lock_it != locked_hints.end() && lock_it->second == summary.version);
        if (summary.yanked && !is_locked) {
            continue;
        }
        // Quick local check against all already-chosen packages' constraints on `*next_pkg`
        bool ok = true;
        for (const auto& [pkg, v] : chosen) {
            const auto dit = provider.deps_.find(std::make_pair(pkg, v));
            if (dit == provider.deps_.end()) {
                continue;
            }
            for (const auto& dep : dit->second) {
                if (dep.package == *next_pkg && !dep.range.contains(summary.version)) {
                    ok = false;
                    break;
                }
            }
            if (!ok) {
                break;
            }
        }
        if (!ok) {
            continue;
        }

        chosen.emplace(*next_pkg, summary.version);
        if (brute_force_dfs(provider, locked_hints, chosen)) {
            return true;
        }
        chosen.erase(*next_pkg);
    }
    return false;
}

[[nodiscard]] bool
brute_force_sat(const MemoryProvider& provider, const std::string& root_pkg,
                const Version& root_ver,
                const std::map<std::string, Version, std::less<>>& locked_hints) {
    std::map<std::string, Version, std::less<>> chosen;
    chosen.emplace(root_pkg, root_ver);
    return brute_force_dfs(provider, locked_hints, chosen);
}

// Verifies that a Resolution satisfies every constraint, yanked policy, and reachability invariant.
[[nodiscard]] bool verify_solution(const MemoryProvider& provider, const std::string& root_pkg,
                                   const Version& root_ver,
                                   const std::map<std::string, Version, std::less<>>& locked_hints,
                                   const Resolution& res) {
    const auto rit = res.packages.find(root_pkg);
    if (rit == res.packages.end() || rit->second != root_ver) {
        return false;
    }

    // Check every non-root package version exists and respects yanked policy
    for (const auto& [pkg, v] : res.packages) {
        if (pkg == root_pkg) {
            continue;
        }
        const auto vit = provider.versions_.find(pkg);
        if (vit == provider.versions_.end()) {
            return false;
        }
        const auto lock_it = locked_hints.find(pkg);
        bool found = false;
        for (const auto& s : vit->second) {
            if (s.version == v) {
                const bool is_locked = (lock_it != locked_hints.end() && lock_it->second == v);
                if (s.yanked && !is_locked) {
                    return false;
                }
                found = true;
                break;
            }
        }
        if (!found) {
            return false;
        }
    }

    // Check every dependency constraint + reachability from root via BFS
    std::set<std::string, std::less<>> reachable;
    std::deque<std::string> q;
    reachable.insert(root_pkg);
    q.push_back(root_pkg);
    while (!q.empty()) {
        const std::string cur = std::move(q.front());
        q.pop_front();
        const Version& cv = res.packages.at(cur);
        const auto dit = provider.deps_.find(std::make_pair(cur, cv));
        if (dit == provider.deps_.end()) {
            continue;
        }
        for (const auto& dep : dit->second) {
            const auto pit = res.packages.find(dep.package);
            if (pit == res.packages.end()) {
                return false;
            }
            if (!dep.range.contains(pit->second)) {
                return false;
            }
            if (reachable.insert(dep.package).second) {
                q.push_back(dep.package);
            }
        }
    }

    return reachable.size() == res.packages.size();
}

void test_diamonds(argo::test::Context& ctx) {
    // 1. Satisfiable diamond requiring downgrade of shared dependency
    {
        MemoryProvider p;
        p.add_version("app", ver("1.0.0"), {{"foo", req("^1.0.0")}, {"bar", req("^1.0.0")}});
        p.add_version("foo", ver("1.1.0"), {{"shared", req("^2.0.0")}});
        p.add_version("foo", ver("1.0.0"), {{"shared", req("^1.0.0")}});
        p.add_version("bar", ver("1.0.0"), {{"shared", req("^1.0.0")}});
        p.add_version("shared", ver("2.0.0"));
        p.add_version("shared", ver("1.2.0"));

        const auto res = solve_pubgrub("app", ver("1.0.0"), p);
        ctx.expect(res.has_value(), "diamond with downgrade solves cleanly");
        if (res) {
            ctx.expect_eq(res->packages.at("foo").to_string(), std::string("1.0.0"),
                          "foo downgraded to 1.0.0");
            ctx.expect_eq(res->packages.at("bar").to_string(), std::string("1.0.0"), "bar 1.0.0");
            ctx.expect_eq(res->packages.at("shared").to_string(), std::string("1.2.0"),
                          "shared 1.2.0");
            ctx.expect(verify_solution(p, "app", ver("1.0.0"), {}, *res),
                       "diamond solution verified");
        }
    }

    // 2. Unsatisfiable diamond with human-readable trace
    {
        MemoryProvider p;
        p.add_version("app", ver("1.0.0"), {{"foo", req("^1.0.0")}, {"bar", req("^1.0.0")}});
        p.add_version("foo", ver("1.0.0"), {{"baz", req("^2.0.0")}});
        p.add_version("bar", ver("1.0.0"), {{"baz", req("^1.0.0")}});
        p.add_version("baz", ver("1.0.0"));
        p.add_version("baz", ver("2.0.0"));

        const auto res = solve_pubgrub("app", ver("1.0.0"), p);
        ctx.expect(!res.has_value(), "unsatisfiable diamond returns error");
        if (!res) {
            ctx.expect(!res.error().trace.empty(), "error trace is non-empty");
            ctx.expect(res.error().trace.contains("foo"), "trace mentions foo");
            ctx.expect(res.error().trace.contains("bar"), "trace mentions bar");
            ctx.expect(res.error().trace.contains("baz"), "trace mentions baz");
            ctx.expect(res.error().trace.contains("version solving failed"),
                       "trace ends with version solving failed");
        }
    }
}

void test_conflict_learning_and_backjumping(argo::test::Context& ctx) {
    // Classic CDCL backjumping scenario:
    // `app` depends on `a ^1.0`, `b ^1.0`, and `unrelated ^1.0`.
    // `unrelated` has 25 versions (all independent of `a`/`b`).
    // `a` has 30 versions 1.0.0..1.29.0; 1.1.0..1.29.0 depend on `c ^2.0` (only c 1.0 exists),
    // while `a 1.0.0` depends on `c ^1.0`.
    // `b` has 20 versions 1.0.0..1.19.0 depending on `c ^1.0`.
    // Without CDCL learning/backjumping, chronological backtracking would thrash over `b` x
    // `unrelated`.
    {
        MemoryProvider p;
        p.add_version("app", ver("1.0.0"),
                      {{"a", req("^1.0.0")}, {"b", req("^1.0.0")}, {"unrelated", req("^1.0.0")}});
        for (std::uint64_t i = 0; i < 25; ++i) {
            p.add_version("unrelated", Version{1, i, 0, {}, {}});
        }
        p.add_version("a", ver("1.0.0"), {{"c", req("^1.0.0")}});
        for (std::uint64_t i = 1; i < 30; ++i) {
            p.add_version("a", Version{1, i, 0, {}, {}}, {{"c", req("^2.0.0")}});
        }
        for (std::uint64_t i = 0; i < 20; ++i) {
            p.add_version("b", Version{1, i, 0, {}, {}}, {{"c", req("^1.0.0")}});
        }
        p.add_version("c", ver("1.0.0"));

        const auto res = solve_pubgrub("app", ver("1.0.0"), p);
        ctx.expect(res.has_value(), "backjumping graph solves");
        if (res) {
            ctx.expect_eq(res->packages.at("a").to_string(), std::string("1.0.0"),
                          "found compatible a 1.0.0");
            ctx.expect_eq(res->packages.at("b").to_string(), std::string("1.19.0"),
                          "kept highest b 1.19.0");
            ctx.expect_eq(res->packages.at("unrelated").to_string(), std::string("1.24.0"),
                          "kept highest unrelated 1.24.0");
            ctx.expect(verify_solution(p, "app", ver("1.0.0"), {}, *res),
                       "backjumping solution verified");
            // Verify CDCL did not explore cartesian product (should inspect ~32 dep sets, not
            // 15000)
            ctx.expect(p.dep_calls < 60,
                       std::format("CDCL stayed linear (dep_calls={})", p.dep_calls));
        }
    }

    // Shared sub-proof numbering in derivation trace:
    // Both `left` and `right` have two versions that collide via shared conflicts -> numbered `(1)`
    {
        MemoryProvider p;
        p.add_version("app", ver("1.0.0"), {{"left", req("^1.0.0")}, {"right", req("^1.0.0")}});
        p.add_version("left", ver("1.0.0"), {{"mid", req("^1.0.0")}});
        p.add_version("left", ver("1.1.0"), {{"mid", req("^2.0.0")}});
        p.add_version("right", ver("1.0.0"), {{"mid", req("^3.0.0")}});
        p.add_version("right", ver("1.1.0"), {{"mid", req("^4.0.0")}});
        p.add_version("mid", ver("1.0.0"));
        p.add_version("mid", ver("2.0.0"));
        p.add_version("mid", ver("3.0.0"));
        p.add_version("mid", ver("4.0.0"));

        const auto res = solve_pubgrub("app", ver("1.0.0"), p);
        ctx.expect(!res.has_value(), "multi-branch conflict fails");
        if (!res) {
            ctx.expect(res.error().trace.contains("(1)"),
                       "complex derivation trace uses numbered reference (1)");
            ctx.expect(res.error().trace.contains("version solving failed"),
                       "complex trace reaches root conclusion");
        }
    }
}

void test_yanked_and_locked_hints(argo::test::Context& ctx) {
    // 1. Yanked highest version is skipped unless locked
    {
        MemoryProvider p;
        p.add_version("app", ver("1.0.0"), {{"lib", req("^1.0.0")}});
        p.add_version("lib", ver("1.0.0"), {}, /*yanked=*/false);
        p.add_version("lib", ver("1.2.0"), {}, /*yanked=*/true);

        const auto unlocked = solve_pubgrub("app", ver("1.0.0"), p);
        ctx.expect(unlocked.has_value(), "unlocked skips yanked 1.2.0");
        if (unlocked) {
            ctx.expect_eq(unlocked->packages.at("lib").to_string(), std::string("1.0.0"),
                          "unlocked picks non-yanked 1.0.0");
        }

        // Now pin yanked 1.2.0 in locked_hints -> permitted and preferred!
        const std::map<std::string, Version, std::less<>> hints = {{"lib", ver("1.2.0")}};
        const auto locked = solve_pubgrub("app", ver("1.0.0"), p, hints);
        ctx.expect(locked.has_value(), "locked_hints allows pinned yanked 1.2.0");
        if (locked) {
            ctx.expect_eq(locked->packages.at("lib").to_string(), std::string("1.2.0"),
                          "locked picks pinned yanked 1.2.0");
        }
    }

    // 2. All matching versions yanked -> UNSAT unless pinned
    {
        MemoryProvider p;
        p.add_version("app", ver("1.0.0"), {{"only_yanked", req("^1.0.0")}});
        p.add_version("only_yanked", ver("1.0.0"), {}, /*yanked=*/true);

        const auto unlocked = solve_pubgrub("app", ver("1.0.0"), p);
        ctx.expect(!unlocked.has_value(), "all yanked is UNSAT when unlocked");

        const std::map<std::string, Version, std::less<>> hints = {{"only_yanked", ver("1.0.0")}};
        const auto locked = solve_pubgrub("app", ver("1.0.0"), p, hints);
        ctx.expect(locked.has_value(), "all yanked becomes SAT when pinned in locked_hints");
    }

    // 3. Locked non-yanked older version preferred over newer; incompatible lock ignored
    {
        MemoryProvider p;
        p.add_version("app", ver("1.0.0"), {{"lib", req("^1.1.0")}});
        p.add_version("lib", ver("1.0.0"));
        p.add_version("lib", ver("1.1.0"));
        p.add_version("lib", ver("1.5.0"));

        const std::map<std::string, Version, std::less<>> valid_hint = {{"lib", ver("1.1.0")}};
        const auto res1 = solve_pubgrub("app", ver("1.0.0"), p, valid_hint);
        ctx.expect(res1.has_value(), "valid lock hint succeeds");
        if (res1) {
            ctx.expect_eq(res1->packages.at("lib").to_string(), std::string("1.1.0"),
                          "valid lock hint preferred over 1.5.0");
        }

        const std::map<std::string, Version, std::less<>> stale_hint = {{"lib", ver("1.0.0")}};
        const auto res2 = solve_pubgrub("app", ver("1.0.0"), p, stale_hint);
        ctx.expect(res2.has_value(), "stale lock hint falls back cleanly");
        if (res2) {
            ctx.expect_eq(res2->packages.at("lib").to_string(), std::string("1.5.0"),
                          "stale lock hint ignored, picks highest 1.5.0");
        }
    }
}

void test_cycles_and_provider_errors(argo::test::Context& ctx) {
    // 1. Satisfiable 2-cycle: a 1.0 <-> b 1.0
    {
        MemoryProvider p;
        p.add_version("app", ver("1.0.0"), {{"a", req("^1.0.0")}});
        p.add_version("a", ver("1.0.0"), {{"b", req("^1.0.0")}});
        p.add_version("b", ver("1.0.0"), {{"a", req("^1.0.0")}});

        const auto res = solve_pubgrub("app", ver("1.0.0"), p);
        ctx.expect(res.has_value(), "satisfiable 2-cycle solves");
        if (res) {
            ctx.expect(verify_solution(p, "app", ver("1.0.0"), {}, *res),
                       "2-cycle solution verified");
        }
    }

    // 2. Unsatisfiable 2-cycle: a 1.0 -> b ^1.0, b 1.0 -> a ^2.0
    {
        MemoryProvider p;
        p.add_version("app", ver("1.0.0"), {{"a", req("^1.0.0")}});
        p.add_version("a", ver("1.0.0"), {{"b", req("^1.0.0")}});
        p.add_version("b", ver("1.0.0"), {{"a", req("^2.0.0")}});

        const auto res = solve_pubgrub("app", ver("1.0.0"), p);
        ctx.expect(!res.has_value(), "unsatisfiable cycle returns UNSAT");
    }

    // 3. Self-dependencies: satisfiable and unsatisfiable
    {
        MemoryProvider p;
        p.add_version("app", ver("1.0.0"), {{"selfie", req("^1.0.0")}});
        p.add_version("selfie", ver("1.1.0"), {{"selfie", req("^2.0.0")}}); // self-contradicts!
        p.add_version("selfie", ver("1.0.0"), {{"selfie", req("^1.0.0")}}); // self-satisfies!

        const auto res = solve_pubgrub("app", ver("1.0.0"), p);
        ctx.expect(res.has_value(), "self-dependency falls back to self-consistent version");
        if (res) {
            ctx.expect_eq(res->packages.at("selfie").to_string(), std::string("1.0.0"),
                          "picked self-consistent 1.0.0");
        }
    }

    // 4. Cycle back to root, empty-range dep, and duplicate conflicting deps
    {
        MemoryProvider p;
        p.add_version("app", ver("1.0.0"), {{"a", req("^1.0.0")}});
        p.add_version("a", ver("1.1.0"), {{"app", req("^2.0.0")}}); // conflicts with root 1.0.0
        p.add_version("a", ver("1.0.0"), {{"app", req("^1.0.0")}}); // compatible with root 1.0.0

        const auto res = solve_pubgrub("app", ver("1.0.0"), p);
        ctx.expect(res.has_value(), "cycle back to root resolves to compatible version");
        if (res) {
            ctx.expect_eq(res->packages.at("a").to_string(), std::string("1.0.0"),
                          "picked a 1.0.0 compatible with root 1.0.0");
            ctx.expect(verify_solution(p, "app", ver("1.0.0"), {}, *res),
                       "cycle-to-root solution verified");
        }
    }
    {
        MemoryProvider p;
        p.add_version("app", ver("1.0.0"), {{"ghost", VersionSet::empty()}});
        p.add_version("ghost", ver("1.0.0"));

        const auto res = solve_pubgrub("app", ver("1.0.0"), p);
        ctx.expect(!res.has_value(), "empty version range dependency is UNSAT");
        if (!res) {
            ctx.expect(res.error().trace.contains("empty"), "trace mentions empty range");
        }
    }
    {
        MemoryProvider p;
        p.add_version("app", ver("1.0.0"), {{"a", req("^1.0.0")}});
        p.add_version("a", ver("1.1.0"), {{"b", req("^1.0.0")}, {"b", req("^2.0.0")}});
        p.add_version("a", ver("1.0.0"), {{"b", req(">=1.0.0")}, {"b", req("<2.0.0")}});
        p.add_version("b", ver("1.5.0"));
        p.add_version("b", ver("2.0.0"));

        const auto res = solve_pubgrub("app", ver("1.0.0"), p);
        ctx.expect(res.has_value(), "duplicate deps narrow and reject contradictory version");
        if (res) {
            ctx.expect_eq(res->packages.at("a").to_string(), std::string("1.0.0"),
                          "rejected self-conflicting a 1.1.0");
            ctx.expect_eq(res->packages.at("b").to_string(), std::string("1.5.0"),
                          "picked b 1.5.0");
        }
    }

    // 5. Provider failure propagates cleanly
    {
        MemoryProvider p;
        p.add_version("app", ver("1.0.0"), {{"broken", req("^1.0.0")}});
        p.fail_package("broken", "network timeout");

        const auto res = solve_pubgrub("app", ver("1.0.0"), p);
        ctx.expect(!res.has_value(), "provider error fails cleanly");
        if (!res) {
            ctx.expect(res.error().message.contains("network timeout"),
                       "provider error detail preserved");
        }
    }
}

void test_random_graphs_against_brute_force_oracle(argo::test::Context& ctx) {
    // 300 deterministic seeded random dependency graphs (P in [3, 6], V in [1, 4],
    // diamonds, cycles, arbitrary version subsets, yanked flags, and random locked_hints).
    constexpr std::uint32_t kNumGraphs = 300;
    std::mt19937 rng(0xA8602026U);

    const std::vector<Version> version_pool = {
        ver("1.0.0"),
        ver("1.1.0"),
        ver("2.0.0"),
        ver("2.1.0"),
    };

    const std::vector<VersionSet> range_pool = {
        VersionSet::any(),
        req("^1.0.0"),
        req("^2.0.0"),
        req("=1.0.0"),
        req("=1.1.0"),
        req("=2.0.0"),
        req("=2.1.0"),
        req(">=1.1.0, <=2.0.0"),
        req("=1.0.0").union_with(req("=2.1.0")), // disjoint multi-interval constraint!
    };

    std::size_t sat_count = 0;
    std::size_t unsat_count = 0;
    std::size_t mismatch_count = 0;

    for (std::uint32_t g = 0; g < kNumGraphs; ++g) {
        MemoryProvider provider;
        const std::size_t num_pkgs = 3 + (rng() % 4); // 3..6 non-root packages
        std::vector<std::string> pkg_names;
        pkg_names.reserve(num_pkgs);
        for (std::size_t i = 0; i < num_pkgs; ++i) {
            pkg_names.push_back(std::format("p{}", i));
        }

        // Generate root dependencies (1..3 deps)
        std::vector<Dependency> root_deps;
        const std::size_t num_root_deps = 1 + (rng() % std::min<std::size_t>(3, num_pkgs));
        for (std::size_t d = 0; d < num_root_deps; ++d) {
            const std::string& target = pkg_names[rng() % num_pkgs];
            const VersionSet& r = range_pool[rng() % range_pool.size()];
            root_deps.push_back(Dependency{target, r});
        }
        provider.add_version("root", ver("0.1.0"), std::move(root_deps));

        // Generate packages, versions, yanked flags, and dependencies (allowing diamonds & cycles)
        std::map<std::string, Version, std::less<>> locked_hints;
        for (std::size_t i = 0; i < num_pkgs; ++i) {
            const std::size_t num_vers = 1 + (rng() % version_pool.size());
            for (std::size_t vi = 0; vi < num_vers; ++vi) {
                const bool yanked = (rng() % 7) == 0;
                std::vector<Dependency> deps;
                const std::size_t deg = rng() % 3; // 0..2 dependencies per version
                for (std::size_t e = 0; e < deg; ++e) {
                    const std::string& target = pkg_names[rng() % num_pkgs];
                    const VersionSet& r = range_pool[rng() % range_pool.size()];
                    deps.push_back(Dependency{target, r});
                }
                provider.add_version(pkg_names[i], version_pool[vi], std::move(deps), yanked);
            }
            if ((rng() % 4) == 0) {
                locked_hints.emplace(pkg_names[i], version_pool[rng() % num_vers]);
            }
        }

        const bool oracle_sat = brute_force_sat(provider, "root", ver("0.1.0"), locked_hints);
        const auto pg_res = solve_pubgrub("root", ver("0.1.0"), provider, locked_hints);

        if (pg_res.has_value() != oracle_sat) {
            ++mismatch_count;
            ctx.expect(false, std::format("graph {} SAT/UNSAT mismatch: pubgrub={}, oracle={}", g,
                                          pg_res.has_value(), oracle_sat));
            continue;
        }

        if (pg_res.has_value()) {
            ++sat_count;
            if (!verify_solution(provider, "root", ver("0.1.0"), locked_hints, *pg_res)) {
                ++mismatch_count;
                ctx.expect(false, std::format("graph {} PubGrub solution failed verification", g));
            }
        } else {
            ++unsat_count;
            if (pg_res.error().trace.empty()) {
                ++mismatch_count;
                ctx.expect(false, std::format("graph {} UNSAT trace was empty", g));
            }
        }
    }

    ctx.expect_eq(mismatch_count, std::size_t{0},
                  "300 random graphs match brute-force oracle 100%");
    ctx.expect(sat_count > 40 && unsat_count > 40,
               std::format("random suite covers both SAT ({}) and UNSAT ({}) graphs", sat_count,
                           unsat_count));
}

} // namespace

int main() {
    argo::test::Context ctx;
    test_diamonds(ctx);
    test_conflict_learning_and_backjumping(ctx);
    test_yanked_and_locked_hints(ctx);
    test_cycles_and_provider_errors(ctx);
    test_random_graphs_against_brute_force_oracle(ctx);
    return ctx.summary();
}
