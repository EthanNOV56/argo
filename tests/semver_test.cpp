import std;
import argo.test;
import argo.semver;

namespace {

using argo::semver::Bound;
using argo::semver::parse_version;
using argo::semver::parse_version_req;
using argo::semver::Version;
using argo::semver::VersionReq;
using argo::semver::VersionSet;

[[nodiscard]] Version must_ver(std::string_view s) {
    auto res = parse_version(s);
    if (!res) {
        std::println(std::cerr, "unexpected parse_version failure for '{}': {}", s, res.error());
        std::abort();
    }
    return *res;
}

[[nodiscard]] VersionReq must_req(std::string_view s) {
    auto res = parse_version_req(s);
    if (!res) {
        std::println(std::cerr, "unexpected parse_version_req failure for '{}': {}", s,
                     res.error());
        std::abort();
    }
    return *res;
}

void test_version_parsing_and_precedence(argo::test::Context& ctx) {
    // 1. Basic parsing & round-trip formatting
    {
        const auto v = parse_version("1.2.3-alpha.1+build.42");
        ctx.expect(v.has_value(), "parse full SemVer 2.0 version");
        if (v) {
            ctx.expect_eq(v->major, std::uint64_t{1}, "major");
            ctx.expect_eq(v->minor, std::uint64_t{2}, "minor");
            ctx.expect_eq(v->patch, std::uint64_t{3}, "patch");
            ctx.expect_eq(v->pre.size(), std::size_t{2}, "pre count");
            ctx.expect(!v->pre[0].is_numeric, "alpha is alphanumeric");
            ctx.expect(v->pre[1].is_numeric && v->pre[1].num == 1, "1 is numeric");
            ctx.expect_eq(v->build, std::string("build.42"), "build metadata");
            ctx.expect_eq(v->to_string(), std::string("1.2.3-alpha.1+build.42"), "round-trip");
            ctx.expect_eq(argo::semver::to_string(*v), std::string("1.2.3-alpha.1+build.42"),
                          "free to_string");
        }
    }

    // 2. SemVer 2.0 §11.4.4 official precedence chain
    {
        const std::vector<std::string_view> chain = {
            "1.0.0-0",    "1.0.0-0.0",     "1.0.0-1",       "1.0.0-2",
            "1.0.0-10",   "1.0.0-alpha",   "1.0.0-alpha.1", "1.0.0-alpha.beta",
            "1.0.0-beta", "1.0.0-beta.2",  "1.0.0-beta.11", "1.0.0-rc.1",
            "1.0.0",      "1.0.1-alpha",   "1.0.1",         "1.1.0-0",
            "1.1.0",      "2.0.0-alpha.1", "2.0.0",         "2.1.0",
            "2.1.1",
        };
        std::vector<Version> vers;
        vers.reserve(chain.size());
        for (const auto s : chain) {
            vers.push_back(must_ver(s));
        }
        for (std::size_t i = 0; i < vers.size(); ++i) {
            ctx.expect(vers[i] == vers[i], std::format("reflexive: {}", chain[i]));
            for (std::size_t j = i + 1; j < vers.size(); ++j) {
                ctx.expect(vers[i] < vers[j],
                           std::format("precedence: {} < {}", chain[i], chain[j]));
                ctx.expect(vers[j] > vers[i],
                           std::format("antisymmetric: {} > {}", chain[j], chain[i]));
                ctx.expect(vers[i] != vers[j],
                           std::format("not equal: {} != {}", chain[i], chain[j]));
            }
        }
    }

    // 3. Numeric < alphanumeric even when alphanumeric starts with digits/hyphens
    {
        ctx.expect(must_ver("1.0.0-999") < must_ver("1.0.0-001a"),
                   "numeric 999 < alphanumeric 001a");
        ctx.expect(must_ver("1.0.0-0") < must_ver("1.0.0--"), "numeric 0 < non-numeric hyphen '-'");
    }

    // 4. Build metadata MUST be ignored in comparison and equality
    {
        const Version a = must_ver("1.2.3+exp.sha.5114f85");
        const Version b = must_ver("1.2.3+20130313144700");
        const Version c = must_ver("1.2.3");
        ctx.expect(a == b && b == c, "build metadata ignored in ==");
        ctx.expect((a <=> b) == std::strong_ordering::equal, "build metadata ignored in <=>");
        ctx.expect(must_ver("1.0.0-alpha+001") == must_ver("1.0.0-alpha+002"),
                   "build metadata with leading zeros valid and ignored");
    }

    // 5. Strict SemVer 2.0 parse rejection cases
    const std::vector<std::string_view> invalid = {
        "",
        "1",
        "1.2",
        "1.2.3.4",
        "v1.2.3",
        " 1.2.3",
        "1.2.3 ",
        "01.2.3",
        "1.02.3",
        "1.2.03",
        "1.2.3-",
        "1.2.3+",
        "1.2.3-01",
        "1.2.3-alpha..1",
        "1.2.3-alpha_1",
        "1.2.3+build..1",
        "1.2.3+build_1",
        "99999999999999999999999999999.0.0",
    };
    for (const auto bad : invalid) {
        ctx.expect(!parse_version(bad).has_value(), std::format("reject invalid SemVer '{}'", bad));
    }
}

void test_version_req_and_prerelease(argo::test::Context& ctx) {
    // 1. Caret (`^`) and bare shorthand (= caret)
    {
        const auto r = must_req("^1.2.3");
        const auto bare = must_req("1.2.3");
        ctx.expect(r.to_version_set() == bare.to_version_set(), "bare 1.2.3 == ^1.2.3");
        ctx.expect(!r.matches(must_ver("1.2.2")), "^1.2.3 excludes 1.2.2");
        ctx.expect(r.matches(must_ver("1.2.3")), "^1.2.3 includes 1.2.3");
        ctx.expect(r.matches(must_ver("1.9.9")), "^1.2.3 includes 1.9.9");
        ctx.expect(!r.matches(must_ver("2.0.0-alpha")), "^1.2.3 excludes 2.0.0-alpha");
        ctx.expect(!r.matches(must_ver("2.0.0")), "^1.2.3 excludes 2.0.0");
        ctx.expect(!r.matches(must_ver("1.3.0-alpha")), "^1.2.3 excludes 1.3.0-alpha");
    }
    {
        const auto r = must_req("^0.2.3");
        ctx.expect(!r.matches(must_ver("0.2.2")), "^0.2.3 excludes 0.2.2");
        ctx.expect(r.matches(must_ver("0.2.3")), "^0.2.3 includes 0.2.3");
        ctx.expect(r.matches(must_ver("0.2.99")), "^0.2.3 includes 0.2.99");
        ctx.expect(!r.matches(must_ver("0.3.0-0")), "^0.2.3 excludes 0.3.0-0");
        ctx.expect(!r.matches(must_ver("0.3.0")), "^0.2.3 excludes 0.3.0");
    }
    {
        const auto r = must_req("^0.0.3");
        ctx.expect(!r.matches(must_ver("0.0.2")), "^0.0.3 excludes 0.0.2");
        ctx.expect(r.matches(must_ver("0.0.3")), "^0.0.3 includes 0.0.3");
        ctx.expect(!r.matches(must_ver("0.0.4-0")), "^0.0.3 excludes 0.0.4-0");
        ctx.expect(!r.matches(must_ver("0.0.4")), "^0.0.3 excludes 0.0.4");
    }
    {
        const auto r00 = must_req("^0.0");
        ctx.expect(r00.matches(must_ver("0.0.0")), "^0.0 includes 0.0.0");
        ctx.expect(r00.matches(must_ver("0.0.9")), "^0.0 includes 0.0.9");
        ctx.expect(!r00.matches(must_ver("0.1.0")), "^0.0 excludes 0.1.0");

        const auto r0 = must_req("^0");
        ctx.expect(r0.matches(must_ver("0.0.0")), "^0 includes 0.0.0");
        ctx.expect(r0.matches(must_ver("0.9.9")), "^0 includes 0.9.9");
        ctx.expect(!r0.matches(must_ver("1.0.0")), "^0 excludes 1.0.0");
    }

    // 2. Tilde (`~`)
    {
        const auto r1 = must_req("~1.2.3");
        ctx.expect(!r1.matches(must_ver("1.2.2")), "~1.2.3 excludes 1.2.2");
        ctx.expect(r1.matches(must_ver("1.2.3")), "~1.2.3 includes 1.2.3");
        ctx.expect(r1.matches(must_ver("1.2.9")), "~1.2.3 includes 1.2.9");
        ctx.expect(!r1.matches(must_ver("1.3.0")), "~1.2.3 excludes 1.3.0");

        const auto r2 = must_req("~1.2");
        ctx.expect(r2.matches(must_ver("1.2.0")), "~1.2 includes 1.2.0");
        ctx.expect(r2.matches(must_ver("1.2.9")), "~1.2 includes 1.2.9");
        ctx.expect(!r2.matches(must_ver("1.3.0")), "~1.2 excludes 1.3.0");

        const auto r3 = must_req("~1");
        ctx.expect(r3.matches(must_ver("1.0.0")), "~1 includes 1.0.0");
        ctx.expect(r3.matches(must_ver("1.9.9")), "~1 includes 1.9.9");
        ctx.expect(!r3.matches(must_ver("2.0.0")), "~1 excludes 2.0.0");
    }

    // 3. Wildcards (`*`, `X.*`, `X.Y.*`)
    {
        const auto any_req = must_req("*");
        ctx.expect(any_req.matches(must_ver("0.0.0")), "* matches 0.0.0");
        ctx.expect(any_req.matches(must_ver("99.88.77")), "* matches 99.88.77");
        ctx.expect(!any_req.matches(must_ver("1.0.0-alpha")), "* excludes prerelease");

        const auto maj_wild = must_req("1.*");
        ctx.expect(!maj_wild.matches(must_ver("0.9.9")), "1.* excludes 0.9.9");
        ctx.expect(maj_wild.matches(must_ver("1.0.0")), "1.* matches 1.0.0");
        ctx.expect(maj_wild.matches(must_ver("1.9.9")), "1.* matches 1.9.9");
        ctx.expect(!maj_wild.matches(must_ver("2.0.0")), "1.* excludes 2.0.0");

        const auto min_wild = must_req("1.2.*");
        ctx.expect(!min_wild.matches(must_ver("1.1.9")), "1.2.* excludes 1.1.9");
        ctx.expect(min_wild.matches(must_ver("1.2.0")), "1.2.* matches 1.2.0");
        ctx.expect(min_wild.matches(must_ver("1.2.99")), "1.2.* matches 1.2.99");
        ctx.expect(!min_wild.matches(must_ver("1.3.0")), "1.2.* excludes 1.3.0");
    }

    // 4. Exact, relational, and comma intersections
    {
        const auto eq = must_req("=1.2.3");
        ctx.expect(eq.matches(must_ver("1.2.3")), "=1.2.3 matches 1.2.3");
        ctx.expect(eq.matches(must_ver("1.2.3+build")), "=1.2.3 matches 1.2.3+build");
        ctx.expect(!eq.matches(must_ver("1.2.4")), "=1.2.3 excludes 1.2.4");

        const auto range_req = must_req(">= 1.2.0, < 2.0.0");
        ctx.expect(!range_req.matches(must_ver("1.1.9")), ">=1.2.0,<2.0.0 excludes 1.1.9");
        ctx.expect(range_req.matches(must_ver("1.2.0")), ">=1.2.0,<2.0.0 includes 1.2.0");
        ctx.expect(range_req.matches(must_ver("1.9.9")), ">=1.2.0,<2.0.0 includes 1.9.9");
        ctx.expect(!range_req.matches(must_ver("2.0.0-alpha")),
                   ">=1.2.0,<2.0.0 excludes 2.0.0-alpha");
        ctx.expect(!range_req.matches(must_ver("2.0.0")), ">=1.2.0,<2.0.0 excludes 2.0.0");

        const auto gt_le = must_req(">1.0, <=1.5");
        ctx.expect(!gt_le.matches(must_ver("1.0.9")), ">1.0 excludes 1.0.9");
        ctx.expect(gt_le.matches(must_ver("1.1.0")), ">1.0 includes 1.1.0");
        ctx.expect(gt_le.matches(must_ver("1.5.9")), "<=1.5 includes 1.5.9");
        ctx.expect(!gt_le.matches(must_ver("1.6.0")), "<=1.5 excludes 1.6.0");

        // Contradictory intersection yields empty VersionSet
        const auto empty_req = must_req(">=2.0.0, <1.0.0");
        ctx.expect(empty_req.to_version_set().is_empty(), ">=2.0.0, <1.0.0 is empty");
    }

    // 5. Cargo pre-release matching semantics
    {
        const auto pre_caret = must_req("^1.2.3-alpha.1");
        ctx.expect(!pre_caret.matches(must_ver("1.2.3-alpha.0")), "below pre-release floor");
        ctx.expect(pre_caret.matches(must_ver("1.2.3-alpha.1")), "exact pre-release match");
        ctx.expect(pre_caret.matches(must_ver("1.2.3-beta.1")), "later pre-release on same tuple");
        ctx.expect(pre_caret.matches(must_ver("1.2.3")), "release on same tuple");
        ctx.expect(!pre_caret.matches(must_ver("1.2.4-alpha.1")),
                   "pre-release on DIFFERENT tuple 1.2.4 MUST NOT match");
        ctx.expect(pre_caret.matches(must_ver("1.2.4")), "stable 1.2.4 matches");
        ctx.expect(!pre_caret.matches(must_ver("2.0.0-alpha.1")), "2.0.0-alpha.1 excluded");

        const auto pre_window = must_req(">=1.2.3-alpha.1, <1.2.3-rc.1");
        ctx.expect(pre_window.matches(must_ver("1.2.3-beta.2")), "in pre-release window");
        ctx.expect(!pre_window.matches(must_ver("1.2.3-rc.1")), "at exclusive upper pre bound");
        ctx.expect(!pre_window.matches(must_ver("1.2.3")), "above pre-release window");

        // Relational pre-release comparators and build metadata in VersionReq
        const auto lt_pre = must_req("<1.0.0-beta");
        ctx.expect(lt_pre.matches(must_ver("1.0.0-alpha")), "<1.0.0-beta matches 1.0.0-alpha");
        ctx.expect(!lt_pre.matches(must_ver("0.9.0-alpha")),
                   "<1.0.0-beta excludes 0.9.0-alpha (different tuple)");
        ctx.expect(lt_pre.matches(must_ver("0.9.0")), "<1.0.0-beta matches stable 0.9.0");

        const auto eq_pre = must_req("=1.0.0-alpha.1+build.99");
        ctx.expect(eq_pre.matches(must_ver("1.0.0-alpha.1")), "=pre ignores build metadata");
        ctx.expect(!eq_pre.matches(must_ver("1.0.0-alpha.2")), "=pre rejects other pre");

        // Overflow safety on UINT64_MAX version components
        const auto max_caret = must_req("^18446744073709551615.0.0");
        ctx.expect(max_caret.matches(must_ver("18446744073709551615.9.9")),
                   "caret at UINT64_MAX major does not wrap");
        const auto max_tilde = must_req("~1.18446744073709551615.0");
        ctx.expect(max_tilde.matches(must_ver("1.18446744073709551615.5")),
                   "tilde at UINT64_MAX minor does not wrap");
        ctx.expect(!max_tilde.matches(must_ver("2.0.0")),
                   "tilde at UINT64_MAX minor still caps before next major");
    }

    // 6. Invalid VersionReq rejections
    const std::vector<std::string_view> bad_reqs = {
        "",        ">=1.0,",  ",>=1.0", "^1.*",   "*.1",    "1.*.2",
        "^1.2-rc", "1.2.3.4", "==",     ">=01.0", "1.2.3-",
    };
    for (const auto bad : bad_reqs) {
        ctx.expect(!parse_version_req(bad).has_value(),
                   std::format("reject invalid VersionReq '{}'", bad));
    }
}

void test_to_version_set_for_candidates(argo::test::Context& ctx) {
    const std::vector<Version> candidates = {
        must_ver("1.2.3"),
        must_ver("1.3.0-alpha"),
        must_ver("1.3.0-beta"),
        must_ver("2.0.0-alpha"),
    };

    const std::vector<std::string_view> req_strs = {
        "^1.2.3",
        "*",
        "^1.3.0-alpha",
        ">=1.2.0, <2.0.0",
        "~1.2.3",
        "=1.3.0-alpha",
        "<1.3.0-beta",
    };

    // Differential invariant: `to_version_set_for_candidates(candidates).contains(v) == matches(v)`
    // for every candidate version across all requirements.
    for (const auto req_str : req_strs) {
        const VersionReq req = must_req(req_str);
        const VersionSet filtered = req.to_version_set_for_candidates(candidates);
        for (const auto& cand : candidates) {
            ctx.expect_eq(filtered.contains(cand), req.matches(cand),
                          std::format("filtered '{}' contains {} == matches()", req_str,
                                      cand.to_string()));
        }
    }

    // Explicit spot checks on core requirements
    {
        const VersionSet caret = must_req("^1.2.3").to_version_set_for_candidates(candidates);
        ctx.expect(caret.contains(must_ver("1.2.3")), "^1.2.3 allows 1.2.3");
        ctx.expect(!caret.contains(must_ver("1.3.0-alpha")), "^1.2.3 excludes 1.3.0-alpha");
        ctx.expect(!caret.contains(must_ver("1.3.0-alpha+build.7")),
                   "^1.2.3 excludes 1.3.0-alpha+build.7");
        ctx.expect(!caret.contains(must_ver("1.3.0-beta")), "^1.2.3 excludes 1.3.0-beta");
        ctx.expect(!caret.contains(must_ver("2.0.0-alpha")), "^1.2.3 excludes 2.0.0-alpha");

        const VersionSet wild = must_req("*").to_version_set_for_candidates(candidates);
        ctx.expect(wild.contains(must_ver("1.2.3")), "* allows 1.2.3");
        ctx.expect(!wild.contains(must_ver("1.3.0-alpha")), "* excludes 1.3.0-alpha");
        ctx.expect(!wild.contains(must_ver("1.3.0-beta")), "* excludes 1.3.0-beta");
        ctx.expect(!wild.contains(must_ver("2.0.0-alpha")), "* excludes 2.0.0-alpha");

        const VersionReq pre_req = must_req("^1.3.0-alpha");
        const VersionSet pre_set = pre_req.to_version_set_for_candidates(candidates);
        ctx.expect(!pre_set.contains(must_ver("1.2.3")), "^1.3.0-alpha excludes 1.2.3");
        ctx.expect(pre_set.contains(must_ver("1.3.0-alpha")), "^1.3.0-alpha allows 1.3.0-alpha");
        ctx.expect(pre_set.contains(must_ver("1.3.0-beta")), "^1.3.0-alpha allows 1.3.0-beta");
        ctx.expect(!pre_set.contains(must_ver("2.0.0-alpha")), "^1.3.0-alpha excludes 2.0.0-alpha");
        ctx.expect(pre_set == pre_req.to_version_set(),
                   "^1.3.0-alpha with no disallowed in-range prerelease preserves clean interval");
    }

    // Empty or stable-only candidate lists preserve `to_version_set()` cleanly
    {
        const VersionReq caret_req = must_req("^1.2.3");
        const std::vector<Version> empty_cands;
        const std::vector<Version> stable_cands = {must_ver("1.2.3"), must_ver("1.4.0")};
        ctx.expect(caret_req.to_version_set_for_candidates(empty_cands) ==
                       caret_req.to_version_set(),
                   "empty candidates preserves raw VersionSet");
        ctx.expect(caret_req.to_version_set_for_candidates(stable_cands) ==
                       caret_req.to_version_set(),
                   "stable-only candidates preserves raw VersionSet");
    }
}

void test_version_set_boolean_algebra(argo::test::Context& ctx) {
    const Version v0 = must_ver("0.1.0");
    const Version v1 = must_ver("1.0.0");
    const Version v15 = must_ver("1.5.0");
    const Version v2 = must_ver("2.0.0");
    const Version v3 = must_ver("3.0.0");
    const Version v4 = must_ver("4.0.0");

    // Representative sample of VersionSets covering empty, any, singletons, half-open,
    // closed, open, multi-interval unions, complements, and holey sets.
    const std::vector<VersionSet> sets = {
        VersionSet::empty(),
        VersionSet::any(),
        VersionSet::singleton(v1),
        VersionSet::singleton(v2),
        VersionSet::range(Bound::included(v1), Bound::excluded(v2)),
        VersionSet::range(Bound::excluded(v1), Bound::included(v2)),
        VersionSet::range(Bound::included(v2), Bound::excluded(v3)),
        VersionSet::range(Bound::unbounded(), Bound::excluded(v1)),
        VersionSet::range(Bound::included(v3), Bound::unbounded()),
        VersionSet::range(Bound::included(v1), Bound::excluded(v2))
            .union_with(VersionSet::range(Bound::excluded(v2), Bound::included(v3))), // hole at v2
        VersionSet::singleton(v1).union_with(VersionSet::singleton(v3)),
        VersionSet::range(Bound::included(v0), Bound::included(v15))
            .union_with(VersionSet::range(Bound::excluded(v2), Bound::excluded(v4))),
        VersionSet::singleton(v2).complement(),
    };

    const std::vector<Version> probes = {
        must_ver("0.0.1"), v0, must_ver("0.5.0"), v1, must_ver("1.2.0"), v15, must_ver("1.9.9"), v2,
        must_ver("2.5.0"), v3, must_ver("3.5.0"), v4, must_ver("5.0.0"),
    };

    // Touching interval coalescing checks
    {
        // [1.0, 2.0) U [2.0, 3.0) == [1.0, 3.0)
        const auto a = VersionSet::range(Bound::included(v1), Bound::excluded(v2));
        const auto b = VersionSet::range(Bound::included(v2), Bound::excluded(v3));
        const auto u = a.union_with(b);
        ctx.expect_eq(u.intervals.size(), std::size_t{1}, "touching [1,2) U [2,3) coalesces");
        ctx.expect(u == VersionSet::range(Bound::included(v1), Bound::excluded(v3)),
                   "coalesced interval equals [1,3)");

        // [1.0, 2.0) U (2.0, 3.0) does NOT coalesce (hole at 2.0)
        const auto c = VersionSet::range(Bound::excluded(v2), Bound::excluded(v3));
        const auto h = a.union_with(c);
        ctx.expect_eq(h.intervals.size(), std::size_t{2}, "[1,2) U (2,3) preserves hole at 2.0");
        ctx.expect(!h.contains(v2), "hole excludes 2.0");

        // Filling the hole with singleton(2.0) coalesces to 1 interval!
        const auto filled = h.union_with(VersionSet::singleton(v2));
        ctx.expect_eq(filled.intervals.size(), std::size_t{1}, "filling hole coalesces");
        ctx.expect(filled == VersionSet::range(Bound::included(v1), Bound::excluded(v3)),
                   "filled equals [1,3)");
    }

    // Unary & binary Boolean algebra laws for all pairs/triples
    for (std::size_t i = 0; i < sets.size(); ++i) {
        const auto& a = sets[i];
        // Double complement: ~~A == A
        ctx.expect(a.complement().complement() == a, std::format("double complement [{}]", i));
        // Complement identities: A U ~A == any, A & ~A == empty
        ctx.expect(a.union_with(a.complement()) == VersionSet::any(),
                   std::format("A U ~A == any [{}]", i));
        ctx.expect(a.intersect(a.complement()) == VersionSet::empty(),
                   std::format("A & ~A == empty [{}]", i));
        // Identity, annihilation, idempotence
        ctx.expect(a.union_with(VersionSet::empty()) == a, std::format("A U 0 == A [{}]", i));
        ctx.expect(a.intersect(VersionSet::any()) == a, std::format("A & 1 == A [{}]", i));
        ctx.expect(a.union_with(VersionSet::any()) == VersionSet::any(),
                   std::format("A U 1 == 1 [{}]", i));
        ctx.expect(a.intersect(VersionSet::empty()) == VersionSet::empty(),
                   std::format("A & 0 == 0 [{}]", i));
        ctx.expect(a.union_with(a) == a, std::format("A U A == A [{}]", i));
        ctx.expect(a.intersect(a) == a, std::format("A & A == A [{}]", i));

        // Probe consistency for complement
        const auto comp_a = a.complement();
        for (const auto& p : probes) {
            ctx.expect(a.contains(p) != comp_a.contains(p),
                       std::format("contains(p) xor complement.contains(p) [{}]", i));
        }

        for (std::size_t j = 0; j < sets.size(); ++j) {
            const auto& b = sets[j];
            // Commutativity
            ctx.expect(a.union_with(b) == b.union_with(a),
                       std::format("union commutativity [{},{}]", i, j));
            ctx.expect(a.intersect(b) == b.intersect(a),
                       std::format("intersect commutativity [{},{}]", i, j));
            // De Morgan's laws
            ctx.expect(a.union_with(b).complement() == a.complement().intersect(b.complement()),
                       std::format("De Morgan ~(A U B) == ~A & ~B [{},{}]", i, j));
            ctx.expect(a.intersect(b).complement() == a.complement().union_with(b.complement()),
                       std::format("De Morgan ~(A & B) == ~A U ~B [{},{}]", i, j));
            // Subset equivalence
            const bool sub = a.is_subset_of(b);
            ctx.expect(sub == (a.intersect(b) == a),
                       std::format("subset iff A & B == A [{},{}]", i, j));
            ctx.expect(sub == (a.union_with(b) == b),
                       std::format("subset iff A U B == B [{},{}]", i, j));

            // Pointwise membership consistency for union and intersect
            const auto u = a.union_with(b);
            const auto inter = a.intersect(b);
            for (const auto& p : probes) {
                ctx.expect(u.contains(p) == (a.contains(p) || b.contains(p)),
                           "pointwise union membership");
                ctx.expect(inter.contains(p) == (a.contains(p) && b.contains(p)),
                           "pointwise intersect membership");
            }
        }
    }

    // Associativity & Distributivity on a diverse subset (8^3 = 512 triples)
    const std::size_t triple_count = std::min<std::size_t>(sets.size(), 8);
    for (std::size_t i = 0; i < triple_count; ++i) {
        for (std::size_t j = 0; j < triple_count; ++j) {
            for (std::size_t k = 0; k < triple_count; ++k) {
                const auto& a = sets[i];
                const auto& b = sets[j];
                const auto& c = sets[k];
                ctx.expect(a.union_with(b).union_with(c) == a.union_with(b.union_with(c)),
                           "union associativity");
                ctx.expect(a.intersect(b).intersect(c) == a.intersect(b.intersect(c)),
                           "intersect associativity");
                ctx.expect(a.intersect(b.union_with(c)) ==
                               a.intersect(b).union_with(a.intersect(c)),
                           "intersect distributes over union");
                ctx.expect(a.union_with(b.intersect(c)) ==
                               a.union_with(b).intersect(a.union_with(c)),
                           "union distributes over intersect");
            }
        }
    }
}

} // namespace

int main() {
    argo::test::Context ctx;
    test_version_parsing_and_precedence(ctx);
    test_version_req_and_prerelease(ctx);
    test_to_version_set_for_candidates(ctx);
    test_version_set_boolean_algebra(ctx);
    return ctx.summary();
}
