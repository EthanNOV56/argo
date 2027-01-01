export module argo.pubgrub;

import std;
import argo.semver;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.pubgrub`)
// PubGrub CDCL dependency version solver with unit propagation, prior-cause
// conflict resolution, non-chronological backjumping, MRV + lockfile-preferred
// decision heuristics, yanked-version gating, and derivation DAG reporting.
// ---------------------------------------------------------------------------

export namespace argo::pubgrub {

struct Dependency {
    std::string package;
    argo::semver::VersionSet range;
};

struct PackageSummary {
    argo::semver::Version version;
    bool yanked = false;
};

class DependencyProvider {
  public:
    virtual ~DependencyProvider() = default;

    // Lists all known versions of `package` (including yanked ones marked via `yanked = true`).
    [[nodiscard]] virtual std::expected<std::vector<PackageSummary>, std::string>
    list_versions(std::string_view package) = 0;

    // Returns the direct dependencies of `package @ version`.
    [[nodiscard]] virtual std::expected<std::vector<Dependency>, std::string>
    dependencies(std::string_view package, const argo::semver::Version& version) = 0;
};

struct Resolution {
    // Selected version for every resolved package (including `root_pkg -> root_ver`).
    std::map<std::string, argo::semver::Version, std::less<>> packages;
};

struct ResolveError {
    std::string message;
    std::string trace;
};

// Solves the dependency graph rooted at `root_pkg @ root_ver`.
// `locked_hints` pins preferred versions (e.g. from Argo.lock); a locked version is preferred
// when it satisfies current constraints and is permitted even if yanked. Unpinned yanked versions
// are excluded from resolution.
[[nodiscard]] std::expected<Resolution, ResolveError>
solve_pubgrub(std::string_view root_pkg, const argo::semver::Version& root_ver,
              DependencyProvider& provider,
              const std::map<std::string, argo::semver::Version, std::less<>>& locked_hints = {});

} // namespace argo::pubgrub

// ---------------------------------------------------------------------------
// PubGrub CDCL Implementation
// ---------------------------------------------------------------------------

namespace argo::pubgrub {

namespace {

using argo::semver::Version;
using argo::semver::VersionSet;

// ---------------------------------------------------------------------------
// Term Algebra over state domain {None} U {Some(v) : v in Version}
//   positive == true  => {Some(v) : v in range}
//   positive == false => {None} U {Some(v) : v not in range}
// ---------------------------------------------------------------------------

struct Term {
    std::string package;
    VersionSet range;
    bool positive = true;

    [[nodiscard]] bool is_empty() const noexcept {
        return positive && range.is_empty();
    }
    [[nodiscard]] bool is_universal() const noexcept {
        return !positive && range.is_empty();
    }

    [[nodiscard]] Term negate() const {
        return Term{package, range, !positive};
    }
};

enum class TermRelation : std::uint8_t {
    Subset,      // S(a) <= S(b): assignment `a` satisfies term `b`
    Disjoint,    // S(a) & S(b) == 0: assignment `a` contradicts term `b`
    Overlapping, // Neither satisfied nor contradicted
};

[[nodiscard]] TermRelation term_relation(const Term& a, const Term& b) {
    if (a.positive && b.positive) {
        if (a.range.is_subset_of(b.range)) {
            return TermRelation::Subset;
        }
        if (a.range.is_disjoint(b.range)) {
            return TermRelation::Disjoint;
        }
        return TermRelation::Overlapping;
    }
    if (a.positive && !b.positive) {
        if (a.range.is_disjoint(b.range)) {
            return TermRelation::Subset;
        }
        if (a.range.is_subset_of(b.range)) {
            return TermRelation::Disjoint;
        }
        return TermRelation::Overlapping;
    }
    if (!a.positive && b.positive) {
        if (b.range.is_subset_of(a.range)) {
            return TermRelation::Disjoint;
        }
        return TermRelation::Overlapping;
    }
    // !a.positive && !b.positive
    if (b.range.is_subset_of(a.range)) {
        return TermRelation::Subset;
    }
    return TermRelation::Overlapping;
}

[[nodiscard]] Term term_intersect(const Term& a, const Term& b) {
    if (a.positive && b.positive) {
        return Term{a.package, a.range.intersect(b.range), true};
    }
    if (a.positive && !b.positive) {
        return Term{a.package, a.range.difference(b.range), true};
    }
    if (!a.positive && b.positive) {
        return Term{a.package, b.range.difference(a.range), true};
    }
    return Term{a.package, a.range.union_with(b.range), false};
}

[[nodiscard]] Term term_union(const Term& a, const Term& b) {
    if (a.positive && b.positive) {
        return Term{a.package, a.range.union_with(b.range), true};
    }
    if (a.positive && !b.positive) {
        return Term{a.package, b.range.difference(a.range), false};
    }
    if (!a.positive && b.positive) {
        return Term{a.package, a.range.difference(b.range), false};
    }
    return Term{a.package, a.range.intersect(b.range), false};
}

// ---------------------------------------------------------------------------
// Incompatibilities & Cause DAG
// ---------------------------------------------------------------------------

struct RootCause {};

struct NoVersionsCause {
    std::string package;
    VersionSet range;
};

struct DependencyCause {
    std::string package;
    VersionSet package_range;
    std::string dep;
    VersionSet dep_range;
};

struct DerivedCause {
    std::size_t cause1 = 0;
    std::size_t cause2 = 0;
};

using Cause = std::variant<RootCause, NoVersionsCause, DependencyCause, DerivedCause>;

struct Incompatibility {
    // Sorted by `package`, at most one term per package, no universal/empty terms.
    std::vector<Term> terms;
    Cause cause;
};

// Normalizes a raw term vector into canonical sorted-by-package form.
// Returns std::nullopt if the incompatibility is vacuous (contains an empty term).
[[nodiscard]] std::optional<std::vector<Term>> normalize_terms(std::vector<Term> raw) {
    std::map<std::string, Term, std::less<>> merged;
    for (auto& t : raw) {
        if (t.is_universal()) {
            continue;
        }
        if (t.is_empty()) {
            return std::nullopt;
        }
        auto it = merged.find(t.package);
        if (it == merged.end()) {
            merged.emplace(t.package, std::move(t));
        } else {
            it->second = term_intersect(it->second, t);
            if (it->second.is_empty()) {
                return std::nullopt;
            }
            if (it->second.is_universal()) {
                merged.erase(it);
            }
        }
    }
    std::vector<Term> out;
    out.reserve(merged.size());
    for (auto& [_, term] : merged) {
        out.push_back(std::move(term));
    }
    return out;
}

// ---------------------------------------------------------------------------
// Partial Solution
// ---------------------------------------------------------------------------

struct Assignment {
    Term term;
    std::size_t decision_level = 0;
    std::optional<std::size_t> cause_id; // nullopt => Decision
    std::optional<Version> decided_ver;
};

struct PackageState {
    Term term;
    bool is_decided = false;
    Version decided_version;
};

struct PartialSolution {
    std::vector<Assignment> trail;
    std::map<std::string, PackageState, std::less<>> states;
    std::size_t current_level = 0;

    void push_assignment(Term term, std::size_t level, std::optional<std::size_t> cause_id,
                         std::optional<Version> decided_ver = std::nullopt) {
        const std::string pkg = term.package;
        auto it = states.find(pkg);
        if (it == states.end()) {
            PackageState st{term, decided_ver.has_value(), decided_ver.value_or(Version{})};
            states.emplace(pkg, std::move(st));
        } else {
            it->second.term = term_intersect(it->second.term, term);
            if (decided_ver.has_value()) {
                it->second.is_decided = true;
                it->second.decided_version = *decided_ver;
            }
        }
        trail.push_back(Assignment{std::move(term), level, cause_id, std::move(decided_ver)});
    }

    // Backtracks to `target_level`, discarding all assignments at levels > `target_level`,
    // and rebuilds `states` cleanly while keeping `root_pkg` marked decided at level 0.
    void backtrack(std::size_t target_level, std::string_view root_pkg, const Version& root_ver) {
        while (!trail.empty() && trail.back().decision_level > target_level) {
            trail.pop_back();
        }
        current_level = target_level;
        states.clear();
        for (const auto& asgn : trail) {
            auto it = states.find(asgn.term.package);
            if (it == states.end()) {
                PackageState st{asgn.term, asgn.decided_ver.has_value(),
                                asgn.decided_ver.value_or(Version{})};
                states.emplace(asgn.term.package, std::move(st));
            } else {
                it->second.term = term_intersect(it->second.term, asgn.term);
                if (asgn.decided_ver.has_value()) {
                    it->second.is_decided = true;
                    it->second.decided_version = *asgn.decided_ver;
                }
            }
        }
        if (auto it = states.find(root_pkg); it != states.end()) {
            it->second.is_decided = true;
            it->second.decided_version = root_ver;
        }
    }

    [[nodiscard]] TermRelation relation_to(const Term& term) const {
        const auto it = states.find(term.package);
        if (it == states.end()) {
            return TermRelation::Overlapping;
        }
        return term_relation(it->second.term, term);
    }

    // Finds the earliest index in `trail` at which the accumulated assignments for `term.package`
    // satisfy `term`.
    [[nodiscard]] std::size_t satisfier_index(const Term& term) const {
        std::optional<Term> accum;
        for (std::size_t i = 0; i < trail.size(); ++i) {
            if (trail[i].term.package != term.package) {
                continue;
            }
            if (!accum.has_value()) {
                accum = trail[i].term;
            } else {
                accum = term_intersect(*accum, trail[i].term);
            }
            if (term_relation(*accum, term) == TermRelation::Subset) {
                return i;
            }
        }
        return trail.size();
    }

    // Given `sat_idx = satisfier_index(term)`, if `trail[sat_idx].term` alone does not satisfy
    // `term`, returns the earliest index `j < sat_idx` such that
    // `accum(trail[0..j]) & trail[sat_idx].term` satisfies `term`.
    [[nodiscard]] std::optional<std::size_t> previous_satisfier_index(const Term& term,
                                                                      std::size_t sat_idx) const {
        const Term& sat_term = trail[sat_idx].term;
        if (term_relation(sat_term, term) == TermRelation::Subset) {
            return std::nullopt;
        }
        std::optional<Term> accum;
        for (std::size_t i = 0; i < sat_idx; ++i) {
            if (trail[i].term.package != term.package) {
                continue;
            }
            if (!accum.has_value()) {
                accum = trail[i].term;
            } else {
                accum = term_intersect(*accum, trail[i].term);
            }
            const Term combined = term_intersect(*accum, sat_term);
            if (term_relation(combined, term) == TermRelation::Subset) {
                return i;
            }
        }
        return std::nullopt;
    }
};

enum class IncompEvalKind : std::uint8_t {
    Satisfied,
    AlmostSatisfied,
    Contradicted,
    Inconclusive,
};

struct IncompEval {
    IncompEvalKind kind = IncompEvalKind::Inconclusive;
    std::size_t unsatisfied_term_idx = 0;
};

[[nodiscard]] IncompEval evaluate_incompatibility(const Incompatibility& inc,
                                                  const PartialSolution& sol) {
    std::optional<std::size_t> unsatisfied;
    for (std::size_t i = 0; i < inc.terms.size(); ++i) {
        const auto rel = sol.relation_to(inc.terms[i]);
        if (rel == TermRelation::Disjoint) {
            return IncompEval{IncompEvalKind::Contradicted, 0};
        }
        if (rel == TermRelation::Overlapping) {
            if (unsatisfied.has_value()) {
                return IncompEval{IncompEvalKind::Inconclusive, 0};
            }
            unsatisfied = i;
        }
    }
    if (!unsatisfied.has_value()) {
        return IncompEval{IncompEvalKind::Satisfied, 0};
    }
    return IncompEval{IncompEvalKind::AlmostSatisfied, *unsatisfied};
}

// ---------------------------------------------------------------------------
// Human-Readable Derivation DAG Formatter
// ---------------------------------------------------------------------------

[[nodiscard]] std::string format_term_positive(const Term& t) {
    if (t.range.is_any()) {
        return std::format("any version of {}", t.package);
    }
    return std::format("{} {}", t.package, t.range.to_string());
}

[[nodiscard]] std::string describe_incompatibility(const Incompatibility& inc,
                                                   std::string_view root_pkg,
                                                   const Version& root_ver) {
    if (std::holds_alternative<RootCause>(inc.cause)) {
        return std::format("{} {} is required", root_pkg, root_ver.to_string());
    }
    if (const auto* nv = std::get_if<NoVersionsCause>(&inc.cause)) {
        return std::format("no versions of {} match {}", nv->package, nv->range.to_string());
    }
    if (const auto* dep = std::get_if<DependencyCause>(&inc.cause)) {
        if (dep->dep_range.is_empty()) {
            return std::format("{} {} depends on {} with an empty version range", dep->package,
                               dep->package_range.to_string(), dep->dep);
        }
        return std::format("{} {} depends on {} {}", dep->package, dep->package_range.to_string(),
                           dep->dep, dep->dep_range.to_string());
    }

    // Derived incompatibility description
    if (inc.terms.empty() ||
        (inc.terms.size() == 1 && inc.terms[0].package == root_pkg && inc.terms[0].positive)) {
        return "version solving failed";
    }
    if (inc.terms.size() == 1) {
        const auto& t = inc.terms[0];
        if (t.positive) {
            return std::format("{} is forbidden", format_term_positive(t));
        }
        return std::format("{} is required", format_term_positive(t));
    }
    if (inc.terms.size() == 2) {
        const auto& a = inc.terms[0];
        const auto& b = inc.terms[1];
        if (a.positive && b.positive) {
            return std::format("{} is incompatible with {}", format_term_positive(a),
                               format_term_positive(b));
        }
        if (a.positive && !b.positive) {
            return std::format("{} requires {}", format_term_positive(a), format_term_positive(b));
        }
        if (!a.positive && b.positive) {
            return std::format("{} requires {}", format_term_positive(b), format_term_positive(a));
        }
    }

    std::string out;
    for (std::size_t i = 0; i < inc.terms.size(); ++i) {
        if (i > 0) {
            out += " and ";
        }
        const auto& t = inc.terms[i];
        if (t.positive) {
            out += format_term_positive(t);
        } else {
            out += std::format("not {}", format_term_positive(t));
        }
    }
    out += " are incompatible";
    return out;
}

struct TraceFormatter {
    const std::vector<Incompatibility>& store;
    std::string_view root_pkg;
    const Version& root_ver;

    std::map<std::size_t, std::size_t> ref_counts;
    std::map<std::size_t, std::size_t> line_numbers;
    std::vector<std::string> lines;
    std::size_t next_line_number = 0;

    void count_refs(std::size_t id) {
        const auto it = ref_counts.find(id);
        if (it != ref_counts.end()) {
            ++it->second;
            return;
        }
        ref_counts.emplace(id, std::size_t{1});
        if (const auto* der = std::get_if<DerivedCause>(&store[id].cause)) {
            count_refs(der->cause1);
            count_refs(der->cause2);
        }
    }

    [[nodiscard]] bool is_derived(std::size_t id) const {
        return std::holds_alternative<DerivedCause>(store[id].cause);
    }

    [[nodiscard]] std::string ref_text(std::size_t id) const {
        const std::string desc = describe_incompatibility(store[id], root_pkg, root_ver);
        if (const auto it = line_numbers.find(id); it != line_numbers.end()) {
            return std::format("{} ({})", desc, it->second);
        }
        return desc;
    }

    void emit_line(std::size_t id, std::string text, bool force_number) {
        const bool shared = ref_counts[id] > 1;
        if (shared || force_number) {
            const std::size_t num = ++next_line_number;
            line_numbers[id] = num;
            lines.push_back(std::format("({}) {}", num, text));
        } else {
            lines.push_back(std::move(text));
        }
    }

    void visit(std::size_t id, bool force_number) {
        if (line_numbers.contains(id)) {
            return;
        }
        const auto* der = std::get_if<DerivedCause>(&store[id].cause);
        if (der == nullptr) {
            emit_line(id, describe_incompatibility(store[id], root_pkg, root_ver) + ".",
                      force_number);
            return;
        }

        const std::size_t c1 = der->cause1;
        const std::size_t c2 = der->cause2;
        const bool d1 = is_derived(c1) && !line_numbers.contains(c1);
        const bool d2 = is_derived(c2) && !line_numbers.contains(c2);
        const std::string conclusion = describe_incompatibility(store[id], root_pkg, root_ver);

        if (!d1 && !d2) {
            emit_line(id,
                      std::format("Because {} and {}, {}.", ref_text(c1), ref_text(c2), conclusion),
                      force_number);
            return;
        }
        if (d1 && !d2) {
            visit(c1, false);
            emit_line(id, std::format("And because {}, {}.", ref_text(c2), conclusion),
                      force_number);
            return;
        }
        if (!d1 && d2) {
            visit(c2, false);
            emit_line(id, std::format("And because {}, {}.", ref_text(c1), conclusion),
                      force_number);
            return;
        }

        // Both children are un-visited derived nodes: number `c1` so the combined step can cite it.
        visit(c1, true);
        visit(c2, false);
        emit_line(
            id, std::format("Thus, because {} and {}, {}.", ref_text(c1), ref_text(c2), conclusion),
            force_number);
    }

    [[nodiscard]] ResolveError build(std::size_t root_conflict_id) {
        count_refs(root_conflict_id);
        visit(root_conflict_id, false);
        std::string trace;
        for (std::size_t i = 0; i < lines.size(); ++i) {
            if (i > 0) {
                trace.push_back('\n');
            }
            trace += lines[i];
        }
        std::string msg =
            std::format("failed to resolve dependencies for {} {}", root_pkg, root_ver.to_string());
        return ResolveError{std::move(msg), std::move(trace)};
    }
};

// ---------------------------------------------------------------------------
// Solver Engine
// ---------------------------------------------------------------------------

struct Solver {
    std::string root_pkg;
    Version root_ver;
    DependencyProvider& provider;
    const std::map<std::string, Version, std::less<>>& locked_hints;

    std::vector<Incompatibility> store;
    std::map<std::string, std::vector<std::size_t>, std::less<>> by_pkg;
    PartialSolution sol;

    // Provider caches
    std::map<std::string, std::vector<PackageSummary>, std::less<>> versions_cache;
    std::map<std::pair<std::string, Version>, std::vector<Dependency>> deps_cache;

    std::optional<std::size_t> add_incompatibility(std::vector<Term> raw_terms, Cause cause) {
        auto normalized = normalize_terms(std::move(raw_terms));
        if (!normalized.has_value()) {
            return std::nullopt;
        }
        const std::size_t id = store.size();
        for (const auto& t : *normalized) {
            by_pkg[t.package].push_back(id);
        }
        store.push_back(Incompatibility{std::move(*normalized), std::move(cause)});
        return id;
    }

    [[nodiscard]] bool is_root_conflict(std::size_t id) const {
        const auto& terms = store[id].terms;
        if (terms.empty()) {
            return true;
        }
        return terms.size() == 1 && terms[0].package == root_pkg && terms[0].positive &&
               terms[0].range.contains(root_ver);
    }

    // Prior-cause CDCL conflict resolution.
    // Returns the learned incompatibility ID after backtracking, or
    // std::unexpected(root_conflict_id) if the graph is unsatisfiable.
    [[nodiscard]] std::expected<std::size_t, std::size_t> resolve_conflict(std::size_t incomp_id) {
        std::size_t current_id = incomp_id;

        while (!is_root_conflict(current_id)) {
            const auto& cur_terms = store[current_id].terms;

            // Find term with the most recent satisfier in `sol.trail`.
            std::size_t best_term_idx = 0;
            std::size_t best_sat_idx = 0;
            bool has_best = false;
            std::vector<std::size_t> sat_indices(cur_terms.size(), 0);
            for (std::size_t i = 0; i < cur_terms.size(); ++i) {
                sat_indices[i] = sol.satisfier_index(cur_terms[i]);
                if (!has_best || sat_indices[i] > best_sat_idx) {
                    best_sat_idx = sat_indices[i];
                    best_term_idx = i;
                    has_best = true;
                }
            }

            const Term& most_recent_term = cur_terms[best_term_idx];
            const Assignment& satisfier = sol.trail[best_sat_idx];
            const std::size_t most_recent_level = satisfier.decision_level;

            // Compute previous_level: max decision level among all other terms and any
            // previous satisfier of `most_recent_term`.
            std::size_t previous_level = 0;
            bool has_previous = false;
            for (std::size_t i = 0; i < cur_terms.size(); ++i) {
                if (i == best_term_idx) {
                    continue;
                }
                const std::size_t lvl = sol.trail[sat_indices[i]].decision_level;
                if (!has_previous || lvl > previous_level) {
                    previous_level = lvl;
                    has_previous = true;
                }
            }
            if (const auto prev_sat = sol.previous_satisfier_index(most_recent_term, best_sat_idx);
                prev_sat.has_value()) {
                const std::size_t lvl = sol.trail[*prev_sat].decision_level;
                if (!has_previous || lvl > previous_level) {
                    previous_level = lvl;
                    has_previous = true;
                }
            }

            // Stop and backjump if we reached a Decision or a single term at `most_recent_level`.
            if (!satisfier.cause_id.has_value() || previous_level < most_recent_level) {
                sol.backtrack(previous_level, root_pkg, root_ver);
                return current_id;
            }

            // Resolve `current_id` with `prior_id = *satisfier.cause_id` over
            // `satisfier.term.package`.
            const std::size_t prior_id = *satisfier.cause_id;
            const std::string resolved_pkg = satisfier.term.package;
            const Term t_prior = satisfier.term.negate();

            std::vector<Term> merged;
            merged.reserve(store[current_id].terms.size() + store[prior_id].terms.size());
            for (std::size_t i = 0; i < store[current_id].terms.size(); ++i) {
                if (i != best_term_idx) {
                    merged.push_back(store[current_id].terms[i]);
                }
            }
            for (const auto& pt : store[prior_id].terms) {
                if (pt.package != resolved_pkg) {
                    merged.push_back(pt);
                }
            }

            // Combine `most_recent_term` and `t_prior` via union; drops automatically if universal.
            const Term combined_resolved = term_union(most_recent_term, t_prior);
            if (!combined_resolved.is_universal()) {
                merged.push_back(combined_resolved);
            }

            const auto next_id =
                add_incompatibility(std::move(merged), DerivedCause{current_id, prior_id});
            if (!next_id.has_value()) {
                // Should never happen for valid resolution; treat as root conflict defensively.
                return std::unexpected(current_id);
            }
            current_id = *next_id;
        }

        return std::unexpected(current_id);
    }

    // Unit propagation starting from `initial_pkg`.
    [[nodiscard]] std::expected<void, ResolveError> propagate(std::string initial_pkg) {
        std::deque<std::string> changed;
        std::set<std::string, std::less<>> queued;
        changed.push_back(initial_pkg);
        queued.insert(std::move(initial_pkg));

        while (!changed.empty()) {
            const std::string pkg = std::move(changed.front());
            changed.pop_front();
            queued.erase(pkg);

            auto list_it = by_pkg.find(pkg);
            if (list_it == by_pkg.end()) {
                continue;
            }

            bool conflicted = false;
            // Iterate by index because `resolve_conflict` appends to `store` and `by_pkg`.
            for (std::size_t idx = 0; idx < list_it->second.size(); ++idx) {
                const std::size_t inc_id = list_it->second[idx];
                const auto eval = evaluate_incompatibility(store[inc_id], sol);

                if (eval.kind == IncompEvalKind::Satisfied) {
                    auto resolved = resolve_conflict(inc_id);
                    if (!resolved.has_value()) {
                        TraceFormatter fmt{store, root_pkg, root_ver, {}, {}, {}, 0};
                        return std::unexpected(fmt.build(resolved.error()));
                    }
                    const std::size_t learned_id = *resolved;
                    const auto post_eval = evaluate_incompatibility(store[learned_id], sol);
                    if (post_eval.kind == IncompEvalKind::Satisfied) {
                        TraceFormatter fmt{store, root_pkg, root_ver, {}, {}, {}, 0};
                        return std::unexpected(fmt.build(learned_id));
                    }
                    changed.clear();
                    queued.clear();
                    if (post_eval.kind == IncompEvalKind::AlmostSatisfied) {
                        const Term derived =
                            store[learned_id].terms[post_eval.unsatisfied_term_idx].negate();
                        const std::string d_pkg = derived.package;
                        sol.push_assignment(derived, sol.current_level, learned_id);
                        changed.push_back(d_pkg);
                        queued.insert(d_pkg);
                    }
                    conflicted = true;
                    break;
                }

                if (eval.kind == IncompEvalKind::AlmostSatisfied) {
                    const Term derived = store[inc_id].terms[eval.unsatisfied_term_idx].negate();
                    const std::string d_pkg = derived.package;
                    sol.push_assignment(derived, sol.current_level, inc_id);
                    if (queued.insert(d_pkg).second) {
                        changed.push_back(d_pkg);
                    }
                    // Refresh iterator in case `by_pkg` was unaffected; loop continues safely.
                }
            }
            if (conflicted) {
                continue;
            }
        }
        return {};
    }

    [[nodiscard]] std::expected<const std::vector<PackageSummary>*, ResolveError>
    get_versions(const std::string& pkg) {
        if (const auto it = versions_cache.find(pkg); it != versions_cache.end()) {
            return &it->second;
        }
        auto res = provider.list_versions(pkg);
        if (!res) {
            return std::unexpected(ResolveError{
                std::format("provider failed while listing versions for '{}': {}", pkg,
                            res.error()),
                res.error(),
            });
        }
        auto [it, _] = versions_cache.emplace(pkg, std::move(*res));
        return &it->second;
    }

    // Ensures dependency incompatibilities for `(pkg, ver)` are registered in `store`.
    // Returns true if any newly added dependency incompatibility immediately forbids `(pkg, ver)`.
    [[nodiscard]] std::expected<bool, ResolveError>
    ensure_dependencies_loaded(const std::string& pkg, const Version& ver) {
        const auto key = std::make_pair(pkg, ver);
        if (deps_cache.contains(key)) {
            return false;
        }

        auto deps_res = provider.dependencies(pkg, ver);
        if (!deps_res) {
            return std::unexpected(ResolveError{
                std::format("provider failed while reading dependencies of {} {}: {}", pkg,
                            ver.to_string(), deps_res.error()),
                deps_res.error(),
            });
        }

        auto [it, _] = deps_cache.emplace(key, std::move(*deps_res));
        bool immediate_conflict = false;
        const VersionSet self_singleton = VersionSet::singleton(ver);

        for (const auto& dep : it->second) {
            if (dep.package == pkg) {
                if (dep.range.contains(ver)) {
                    // Self-dependency satisfied by `ver` itself.
                    continue;
                }
                const auto id = add_incompatibility(
                    {Term{pkg, self_singleton, true}},
                    DependencyCause{pkg, self_singleton, dep.package, dep.range});
                if (id.has_value()) {
                    immediate_conflict = true;
                }
                continue;
            }

            const Term pkg_term{pkg, self_singleton, true};
            const Term dep_neg{dep.package, dep.range, false};
            const auto id = add_incompatibility(
                {pkg_term, dep_neg}, DependencyCause{pkg, self_singleton, dep.package, dep.range});
            if (id.has_value()) {
                // Check if all non-`pkg` terms are already satisfied (making `(pkg, ver)`
                // immediately forbidden without needing a decision).
                bool other_all_satisfied = true;
                for (const auto& t : store[*id].terms) {
                    if (t.package == pkg) {
                        continue;
                    }
                    if (sol.relation_to(t) != TermRelation::Subset) {
                        other_all_satisfied = false;
                        break;
                    }
                }
                if (other_all_satisfied) {
                    immediate_conflict = true;
                }
            }
        }
        return immediate_conflict;
    }

    // Collects eligible versions of `pkg` matching `range`, honoring yanked gating + locked_hints.
    [[nodiscard]] std::expected<std::vector<Version>, ResolveError>
    eligible_matching_versions(const std::string& pkg, const VersionSet& range) {
        auto summaries = get_versions(pkg);
        if (!summaries) {
            return std::unexpected(summaries.error());
        }
        const auto lock_it = locked_hints.find(pkg);
        std::vector<Version> out;
        for (const auto& s : **summaries) {
            const bool is_locked = (lock_it != locked_hints.end() && lock_it->second == s.version);
            if (s.yanked && !is_locked) {
                continue;
            }
            if (range.contains(s.version)) {
                out.push_back(s.version);
            }
        }
        return out;
    }

    [[nodiscard]] std::expected<Resolution, ResolveError> run() {
        // 1. Seed root package at decision level 0.
        const VersionSet root_singleton = VersionSet::singleton(root_ver);
        const auto root_inc =
            add_incompatibility({Term{root_pkg, root_singleton, false}}, RootCause{});
        sol.push_assignment(Term{root_pkg, root_singleton, true}, 0, root_inc, root_ver);

        auto root_loaded = ensure_dependencies_loaded(root_pkg, root_ver);
        if (!root_loaded) {
            return std::unexpected(root_loaded.error());
        }

        std::string next_pkg = root_pkg;

        while (true) {
            if (auto prop = propagate(next_pkg); !prop) {
                return std::unexpected(prop.error());
            }

            // Phase C: MRV selection across undecided positive packages.
            std::optional<std::string> chosen_pkg;
            std::size_t best_count = std::numeric_limits<std::size_t>::max();
            std::vector<Version> chosen_versions;

            for (const auto& [pkg, st] : sol.states) {
                if (st.is_decided || !st.term.positive) {
                    continue;
                }
                auto matches = eligible_matching_versions(pkg, st.term.range);
                if (!matches) {
                    return std::unexpected(matches.error());
                }
                if (!chosen_pkg.has_value() || matches->size() < best_count) {
                    chosen_pkg = pkg;
                    best_count = matches->size();
                    chosen_versions = std::move(*matches);
                    if (best_count == 0) {
                        break; // Fail fast on lexicographically first zero-match package
                    }
                }
            }

            if (!chosen_pkg.has_value()) {
                // Every required package has been decided!
                Resolution res;
                for (const auto& [pkg, st] : sol.states) {
                    if (st.is_decided) {
                        res.packages.emplace(pkg, st.decided_version);
                    }
                }
                return res;
            }

            const std::string& pkg = *chosen_pkg;
            const VersionSet required_range = sol.states.at(pkg).term.range;

            if (chosen_versions.empty()) {
                add_incompatibility({Term{pkg, required_range, true}},
                                    NoVersionsCause{pkg, required_range});
                next_pkg = pkg;
                continue;
            }

            // Pick locked version if it satisfies constraints, else highest eligible version.
            Version picked = chosen_versions[0];
            bool found_locked = false;
            if (const auto lock_it = locked_hints.find(pkg); lock_it != locked_hints.end()) {
                for (const auto& v : chosen_versions) {
                    if (v == lock_it->second) {
                        picked = v;
                        found_locked = true;
                        break;
                    }
                }
            }
            if (!found_locked) {
                for (const auto& v : chosen_versions) {
                    if (v > picked) {
                        picked = v;
                    }
                }
            }

            auto immediate_conflict = ensure_dependencies_loaded(pkg, picked);
            if (!immediate_conflict) {
                return std::unexpected(immediate_conflict.error());
            }
            if (*immediate_conflict) {
                // Do not spend a decision level; let propagation exclude `picked`.
                next_pkg = pkg;
                continue;
            }

            ++sol.current_level;
            sol.push_assignment(Term{pkg, VersionSet::singleton(picked), true}, sol.current_level,
                                std::nullopt, picked);
            next_pkg = pkg;
        }
    }
};

} // namespace

std::expected<Resolution, ResolveError>
solve_pubgrub(std::string_view root_pkg, const argo::semver::Version& root_ver,
              DependencyProvider& provider,
              const std::map<std::string, argo::semver::Version, std::less<>>& locked_hints) {
    Solver solver{
        .root_pkg = std::string(root_pkg),
        .root_ver = root_ver,
        .provider = provider,
        .locked_hints = locked_hints,
        .store = {},
        .by_pkg = {},
        .sol = {},
        .versions_cache = {},
        .deps_cache = {},
    };
    return solver.run();
}

} // namespace argo::pubgrub
