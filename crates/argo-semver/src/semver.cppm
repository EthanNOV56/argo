export module argo.semver;

import std;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.semver`)
// Full SemVer 2.0 version parsing/ordering, canonical disjoint-interval
// VersionSet Boolean algebra, and Cargo-compatible VersionReq matching.
// ---------------------------------------------------------------------------

export namespace argo::semver {

struct PreId {
    bool is_numeric = false;
    std::uint64_t num = 0;
    std::string text;

    [[nodiscard]] std::string to_string() const;
    [[nodiscard]] std::strong_ordering operator<=>(const PreId& other) const noexcept;
    [[nodiscard]] bool operator==(const PreId& other) const noexcept;
};

struct Version {
    std::uint64_t major = 0;
    std::uint64_t minor = 0;
    std::uint64_t patch = 0;
    std::vector<PreId> pre;
    std::string build;

    [[nodiscard]] bool is_prerelease() const noexcept {
        return !pre.empty();
    }
    [[nodiscard]] std::string to_string() const;

    // SemVer 2.0 §11 precedence ordering (build metadata is ignored).
    [[nodiscard]] std::strong_ordering operator<=>(const Version& other) const noexcept;
    [[nodiscard]] bool operator==(const Version& other) const noexcept;

    // Returns the lowest possible SemVer 2.0 version for (major, minor, patch): `X.Y.Z-0`.
    [[nodiscard]] static Version lowest_prerelease(std::uint64_t maj, std::uint64_t min,
                                                   std::uint64_t pat);
};

[[nodiscard]] std::expected<Version, std::string> parse_version(std::string_view input);
[[nodiscard]] std::string to_string(const Version& v);

enum class BoundKind : std::uint8_t {
    Unbounded,
    Included,
    Excluded,
};

struct Bound {
    BoundKind kind = BoundKind::Unbounded;
    Version ver;

    [[nodiscard]] static Bound unbounded() noexcept {
        return Bound{BoundKind::Unbounded, {}};
    }
    [[nodiscard]] static Bound included(Version v);
    [[nodiscard]] static Bound excluded(Version v);

    [[nodiscard]] bool operator==(const Bound& other) const noexcept;
};

struct Interval {
    Bound lo;
    Bound hi;

    [[nodiscard]] bool operator==(const Interval& other) const noexcept = default;
};

// Canonical normalized union of sorted, disjoint, non-adjacent non-empty intervals.
struct VersionSet {
    std::vector<Interval> intervals;

    [[nodiscard]] static VersionSet empty() noexcept {
        return VersionSet{};
    }
    [[nodiscard]] static VersionSet any();
    [[nodiscard]] static VersionSet singleton(const Version& v);
    [[nodiscard]] static VersionSet range(Bound lo, Bound hi);

    [[nodiscard]] bool is_empty() const noexcept {
        return intervals.empty();
    }
    [[nodiscard]] bool is_any() const noexcept;

    [[nodiscard]] VersionSet union_with(const VersionSet& other) const;
    [[nodiscard]] VersionSet intersect(const VersionSet& other) const;
    [[nodiscard]] VersionSet complement() const;
    [[nodiscard]] VersionSet difference(const VersionSet& other) const;
    [[nodiscard]] bool is_subset_of(const VersionSet& other) const;
    [[nodiscard]] bool is_disjoint(const VersionSet& other) const;
    [[nodiscard]] bool contains(const Version& v) const;
    [[nodiscard]] std::string to_string() const;

    [[nodiscard]] bool operator==(const VersionSet& other) const noexcept = default;
};

[[nodiscard]] std::string to_string(const VersionSet& set);

enum class ComparatorOp : std::uint8_t {
    Caret,
    Tilde,
    Exact,
    Greater,
    GreaterEq,
    Less,
    LessEq,
    Wildcard,
};

struct Comparator {
    ComparatorOp op = ComparatorOp::Caret;
    std::optional<std::uint64_t> major;
    std::optional<std::uint64_t> minor;
    std::optional<std::uint64_t> patch;
    std::vector<PreId> pre;

    [[nodiscard]] VersionSet to_version_set() const;
    [[nodiscard]] std::string to_string() const;
    [[nodiscard]] bool operator==(const Comparator& other) const noexcept = default;
};

struct VersionReq {
    std::vector<Comparator> comparators;

    // Cargo-compatible matching including pre-release gating semantics.
    [[nodiscard]] bool matches(const Version& v) const;
    // Interval intersection of all comparators.
    [[nodiscard]] VersionSet to_version_set() const;
    // Converts this requirement to a `VersionSet` filtered against `candidates`
    // so Cargo's exact pre-release gating (`matches(v)`) is preserved for every
    // candidate version without losing clean interval formatting for diagnostics.
    [[nodiscard]] VersionSet
    to_version_set_for_candidates(std::span<const Version> candidates) const;
    [[nodiscard]] std::string to_string() const;
    [[nodiscard]] bool operator==(const VersionReq& other) const noexcept = default;
};

[[nodiscard]] std::expected<VersionReq, std::string> parse_version_req(std::string_view input);

} // namespace argo::semver

// ---------------------------------------------------------------------------
// Implementation
// ---------------------------------------------------------------------------

namespace argo::semver {

namespace {

[[nodiscard]] bool is_ascii_digit(char ch) noexcept {
    return ch >= '0' && ch <= '9';
}

[[nodiscard]] bool is_ident_char(char ch) noexcept {
    return (ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
           ch == '-';
}

[[nodiscard]] bool is_wildcard_token(std::string_view tok) noexcept {
    return tok == "*" || tok == "x" || tok == "X";
}

[[nodiscard]] std::string_view trim_ascii(std::string_view sv) noexcept {
    while (!sv.empty() &&
           (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r' || sv.front() == '\n')) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() &&
           (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r' || sv.back() == '\n')) {
        sv.remove_suffix(1);
    }
    return sv;
}

[[nodiscard]] std::expected<std::uint64_t, std::string> parse_u64_strict(std::string_view tok,
                                                                         std::string_view label) {
    if (tok.empty()) {
        return std::unexpected(std::format("empty {} component", label));
    }
    if (tok.size() > 1 && tok.front() == '0') {
        return std::unexpected(
            std::format("leading zero is not allowed in {} component '{}'", label, tok));
    }
    for (const char ch : tok) {
        if (!is_ascii_digit(ch)) {
            return std::unexpected(
                std::format("invalid character '{}' in {} component '{}'", ch, label, tok));
        }
    }
    std::uint64_t value = 0;
    const auto [ptr, ec] = std::from_chars(tok.data(), tok.data() + tok.size(), value);
    if (ec != std::errc{} || ptr != tok.data() + tok.size()) {
        return std::unexpected(std::format("integer overflow in {} component '{}'", label, tok));
    }
    return value;
}

[[nodiscard]] std::expected<std::vector<PreId>, std::string>
parse_prerelease(std::string_view text) {
    if (text.empty()) {
        return std::unexpected("empty pre-release section after '-'");
    }
    std::vector<PreId> ids;
    std::size_t pos = 0;
    while (true) {
        const auto dot = text.find('.', pos);
        const auto part =
            (dot == std::string_view::npos) ? text.substr(pos) : text.substr(pos, dot - pos);
        if (part.empty()) {
            return std::unexpected("empty pre-release identifier");
        }
        bool all_digits = true;
        for (const char ch : part) {
            if (!is_ident_char(ch)) {
                return std::unexpected(
                    std::format("invalid character '{}' in pre-release identifier '{}'", ch, part));
            }
            if (!is_ascii_digit(ch)) {
                all_digits = false;
            }
        }
        if (all_digits) {
            auto parsed = parse_u64_strict(part, "pre-release");
            if (!parsed) {
                return std::unexpected(parsed.error());
            }
            ids.push_back(PreId{.is_numeric = true, .num = *parsed, .text = {}});
        } else {
            ids.push_back(PreId{.is_numeric = false, .num = 0, .text = std::string(part)});
        }
        if (dot == std::string_view::npos) {
            break;
        }
        pos = dot + 1;
    }
    return ids;
}

[[nodiscard]] std::expected<std::string, std::string> parse_build_metadata(std::string_view text) {
    if (text.empty()) {
        return std::unexpected("empty build metadata after '+'");
    }
    std::size_t pos = 0;
    while (true) {
        const auto dot = text.find('.', pos);
        const auto part =
            (dot == std::string_view::npos) ? text.substr(pos) : text.substr(pos, dot - pos);
        if (part.empty()) {
            return std::unexpected("empty build metadata identifier");
        }
        for (const char ch : part) {
            if (!is_ident_char(ch)) {
                return std::unexpected(
                    std::format("invalid character '{}' in build metadata '{}'", ch, part));
            }
        }
        if (dot == std::string_view::npos) {
            break;
        }
        pos = dot + 1;
    }
    return std::string(text);
}

[[nodiscard]] Version strip_build(Version v) noexcept {
    v.build.clear();
    return v;
}

// Lower-bound ordering: Unbounded (-inf) < Included(v) < Excluded(v).
[[nodiscard]] std::strong_ordering compare_lo(const Bound& a, const Bound& b) noexcept {
    if (a.kind == BoundKind::Unbounded && b.kind == BoundKind::Unbounded) {
        return std::strong_ordering::equal;
    }
    if (a.kind == BoundKind::Unbounded) {
        return std::strong_ordering::less;
    }
    if (b.kind == BoundKind::Unbounded) {
        return std::strong_ordering::greater;
    }
    if (const auto cmp = a.ver <=> b.ver; cmp != std::strong_ordering::equal) {
        return cmp;
    }
    if (a.kind == b.kind) {
        return std::strong_ordering::equal;
    }
    return a.kind == BoundKind::Included ? std::strong_ordering::less
                                         : std::strong_ordering::greater;
}

// Upper-bound ordering: Excluded(v) < Included(v) < Unbounded (+inf).
[[nodiscard]] std::strong_ordering compare_hi(const Bound& a, const Bound& b) noexcept {
    if (a.kind == BoundKind::Unbounded && b.kind == BoundKind::Unbounded) {
        return std::strong_ordering::equal;
    }
    if (a.kind == BoundKind::Unbounded) {
        return std::strong_ordering::greater;
    }
    if (b.kind == BoundKind::Unbounded) {
        return std::strong_ordering::less;
    }
    if (const auto cmp = a.ver <=> b.ver; cmp != std::strong_ordering::equal) {
        return cmp;
    }
    if (a.kind == b.kind) {
        return std::strong_ordering::equal;
    }
    return a.kind == BoundKind::Excluded ? std::strong_ordering::less
                                         : std::strong_ordering::greater;
}

[[nodiscard]] bool is_empty_interval(const Bound& lo, const Bound& hi) noexcept {
    if (lo.kind == BoundKind::Unbounded || hi.kind == BoundKind::Unbounded) {
        return false;
    }
    const auto cmp = lo.ver <=> hi.ver;
    if (cmp > 0) {
        return true;
    }
    if (cmp == 0) {
        return !(lo.kind == BoundKind::Included && hi.kind == BoundKind::Included);
    }
    return false;
}

// Assumes compare_lo(a.lo, b.lo) <= 0.
[[nodiscard]] bool intervals_touch_or_overlap(const Interval& a, const Interval& b) noexcept {
    if (a.hi.kind == BoundKind::Unbounded || b.lo.kind == BoundKind::Unbounded) {
        return true;
    }
    const auto cmp = a.hi.ver <=> b.lo.ver;
    if (cmp > 0) {
        return true;
    }
    if (cmp < 0) {
        return false;
    }
    return a.hi.kind == BoundKind::Included || b.lo.kind == BoundKind::Included;
}

[[nodiscard]] Bound flip_bound(const Bound& b) {
    if (b.kind == BoundKind::Included) {
        return Bound::excluded(b.ver);
    }
    if (b.kind == BoundKind::Excluded) {
        return Bound::included(b.ver);
    }
    return Bound::unbounded();
}

[[nodiscard]] bool interval_strictly_below(const Interval& iv, const Version& v) noexcept {
    if (iv.hi.kind == BoundKind::Unbounded) {
        return false;
    }
    const auto cmp = iv.hi.ver <=> v;
    if (cmp < 0) {
        return true;
    }
    return cmp == 0 && iv.hi.kind == BoundKind::Excluded;
}

[[nodiscard]] Bound upper_next_major(std::uint64_t maj) {
    if (maj == std::numeric_limits<std::uint64_t>::max()) {
        return Bound::unbounded();
    }
    return Bound::excluded(Version::lowest_prerelease(maj + 1, 0, 0));
}

[[nodiscard]] Bound upper_next_minor(std::uint64_t maj, std::uint64_t min) {
    if (min == std::numeric_limits<std::uint64_t>::max()) {
        return upper_next_major(maj);
    }
    return Bound::excluded(Version::lowest_prerelease(maj, min + 1, 0));
}

[[nodiscard]] Bound upper_next_patch(std::uint64_t maj, std::uint64_t min, std::uint64_t pat) {
    if (pat == std::numeric_limits<std::uint64_t>::max()) {
        return upper_next_minor(maj, min);
    }
    return Bound::excluded(Version::lowest_prerelease(maj, min, pat + 1));
}

[[nodiscard]] Bound lower_next_major(std::uint64_t maj) {
    if (maj == std::numeric_limits<std::uint64_t>::max()) {
        return Bound::excluded(Version{maj,
                                       std::numeric_limits<std::uint64_t>::max(),
                                       std::numeric_limits<std::uint64_t>::max(),
                                       {},
                                       {}});
    }
    return Bound::included(Version::lowest_prerelease(maj + 1, 0, 0));
}

[[nodiscard]] Bound lower_next_minor(std::uint64_t maj, std::uint64_t min) {
    if (min == std::numeric_limits<std::uint64_t>::max()) {
        return lower_next_major(maj);
    }
    return Bound::included(Version::lowest_prerelease(maj, min + 1, 0));
}

[[nodiscard]] std::expected<Comparator, std::string> parse_single_comparator(std::string_view raw) {
    auto s = trim_ascii(raw);
    if (s.empty()) {
        return std::unexpected("empty version comparator");
    }

    Comparator comp;
    bool explicit_op = false;
    if (s.starts_with(">=")) {
        comp.op = ComparatorOp::GreaterEq;
        s.remove_prefix(2);
        explicit_op = true;
    } else if (s.starts_with("<=")) {
        comp.op = ComparatorOp::LessEq;
        s.remove_prefix(2);
        explicit_op = true;
    } else if (s.starts_with(">")) {
        comp.op = ComparatorOp::Greater;
        s.remove_prefix(1);
        explicit_op = true;
    } else if (s.starts_with("<")) {
        comp.op = ComparatorOp::Less;
        s.remove_prefix(1);
        explicit_op = true;
    } else if (s.starts_with("=")) {
        comp.op = ComparatorOp::Exact;
        s.remove_prefix(1);
        explicit_op = true;
    } else if (s.starts_with("^")) {
        comp.op = ComparatorOp::Caret;
        s.remove_prefix(1);
        explicit_op = true;
    } else if (s.starts_with("~")) {
        comp.op = ComparatorOp::Tilde;
        s.remove_prefix(1);
        explicit_op = true;
    } else {
        comp.op = ComparatorOp::Caret;
    }

    s = trim_ascii(s);
    if (s.empty()) {
        return std::unexpected(std::format("missing version after operator in '{}'", raw));
    }

    // Split optional build metadata `+...`
    std::string_view core_and_pre = s;
    if (const auto plus = core_and_pre.find('+'); plus != std::string_view::npos) {
        auto build_res = parse_build_metadata(core_and_pre.substr(plus + 1));
        if (!build_res) {
            return std::unexpected(build_res.error());
        }
        core_and_pre = core_and_pre.substr(0, plus);
    }

    // Split optional pre-release `-...`
    std::string_view core = core_and_pre;
    bool has_pre = false;
    if (const auto dash = core_and_pre.find('-'); dash != std::string_view::npos) {
        auto pre_res = parse_prerelease(core_and_pre.substr(dash + 1));
        if (!pre_res) {
            return std::unexpected(pre_res.error());
        }
        comp.pre = std::move(*pre_res);
        has_pre = true;
        core = core_and_pre.substr(0, dash);
    }

    if (core.empty()) {
        return std::unexpected(std::format("missing version number in '{}'", raw));
    }

    // Split core into 1..3 dot-separated parts
    std::vector<std::string_view> parts;
    std::size_t pos = 0;
    while (true) {
        const auto dot = core.find('.', pos);
        const auto part =
            (dot == std::string_view::npos) ? core.substr(pos) : core.substr(pos, dot - pos);
        if (part.empty()) {
            return std::unexpected(std::format("empty version segment in '{}'", raw));
        }
        parts.push_back(part);
        if (dot == std::string_view::npos) {
            break;
        }
        pos = dot + 1;
    }

    if (parts.size() > 3) {
        return std::unexpected(std::format("too many version segments in '{}'", raw));
    }

    // Handle wildcard forms: *, X.*, X.Y.*, X.*.*
    const bool any_wildcard = std::ranges::any_of(parts, is_wildcard_token);
    if (any_wildcard) {
        if (explicit_op) {
            return std::unexpected(
                std::format("wildcard cannot be combined with operator in '{}'", raw));
        }
        if (has_pre) {
            return std::unexpected(
                std::format("wildcard cannot carry a pre-release tag in '{}'", raw));
        }
        comp.op = ComparatorOp::Wildcard;
        if (parts.size() == 1) {
            // `*`
            return comp;
        }
        if (is_wildcard_token(parts[0])) {
            return std::unexpected(std::format("invalid wildcard pattern '{}'", raw));
        }
        auto maj = parse_u64_strict(parts[0], "major");
        if (!maj) {
            return std::unexpected(maj.error());
        }
        comp.major = *maj;
        if (parts.size() == 2) {
            // `X.*`
            if (!is_wildcard_token(parts[1])) {
                return std::unexpected(std::format("invalid wildcard pattern '{}'", raw));
            }
            return comp;
        }
        // parts.size() == 3: either `X.*.*` or `X.Y.*`
        if (is_wildcard_token(parts[1])) {
            if (!is_wildcard_token(parts[2])) {
                return std::unexpected(std::format("invalid wildcard pattern '{}'", raw));
            }
            return comp;
        }
        auto min = parse_u64_strict(parts[1], "minor");
        if (!min) {
            return std::unexpected(min.error());
        }
        if (!is_wildcard_token(parts[2])) {
            return std::unexpected(std::format("invalid wildcard pattern '{}'", raw));
        }
        comp.minor = *min;
        return comp;
    }

    // Numeric parts
    auto maj = parse_u64_strict(parts[0], "major");
    if (!maj) {
        return std::unexpected(maj.error());
    }
    comp.major = *maj;

    if (parts.size() >= 2) {
        auto min = parse_u64_strict(parts[1], "minor");
        if (!min) {
            return std::unexpected(min.error());
        }
        comp.minor = *min;
    }
    if (parts.size() == 3) {
        auto pat = parse_u64_strict(parts[2], "patch");
        if (!pat) {
            return std::unexpected(pat.error());
        }
        comp.patch = *pat;
    }

    if (has_pre && !comp.patch.has_value()) {
        return std::unexpected(
            std::format("pre-release requires full major.minor.patch in '{}'", raw));
    }

    return comp;
}

[[nodiscard]] std::string format_interval(const Interval& iv) {
    if (iv.lo.kind == BoundKind::Unbounded && iv.hi.kind == BoundKind::Unbounded) {
        return "*";
    }
    if (iv.lo.kind == BoundKind::Included && iv.hi.kind == BoundKind::Included &&
        iv.lo.ver == iv.hi.ver) {
        return iv.lo.ver.to_string();
    }
    std::string out;
    if (iv.lo.kind != BoundKind::Unbounded) {
        out += (iv.lo.kind == BoundKind::Included) ? ">=" : ">";
        out += iv.lo.ver.to_string();
    }
    if (iv.hi.kind != BoundKind::Unbounded) {
        if (!out.empty()) {
            out += ", ";
        }
        out += (iv.hi.kind == BoundKind::Included) ? "<=" : "<";
        out += iv.hi.ver.to_string();
    }
    return out;
}

} // namespace

// ---------------------------------------------------------------------------
// PreId
// ---------------------------------------------------------------------------

std::string PreId::to_string() const {
    if (is_numeric) {
        return std::to_string(num);
    }
    return text;
}

std::strong_ordering PreId::operator<=>(const PreId& other) const noexcept {
    if (is_numeric && other.is_numeric) {
        return num <=> other.num;
    }
    if (is_numeric != other.is_numeric) {
        // SemVer 2.0 §11.4.3: numeric identifiers always have lower precedence than non-numeric.
        return is_numeric ? std::strong_ordering::less : std::strong_ordering::greater;
    }
    return text <=> other.text;
}

bool PreId::operator==(const PreId& other) const noexcept {
    return (*this <=> other) == std::strong_ordering::equal;
}

// ---------------------------------------------------------------------------
// Version
// ---------------------------------------------------------------------------

std::string Version::to_string() const {
    std::string out = std::format("{}.{}.{}", major, minor, patch);
    if (!pre.empty()) {
        out.push_back('-');
        for (std::size_t i = 0; i < pre.size(); ++i) {
            if (i > 0) {
                out.push_back('.');
            }
            out += pre[i].to_string();
        }
    }
    if (!build.empty()) {
        out.push_back('+');
        out += build;
    }
    return out;
}

std::strong_ordering Version::operator<=>(const Version& other) const noexcept {
    if (const auto cmp = major <=> other.major; cmp != std::strong_ordering::equal) {
        return cmp;
    }
    if (const auto cmp = minor <=> other.minor; cmp != std::strong_ordering::equal) {
        return cmp;
    }
    if (const auto cmp = patch <=> other.patch; cmp != std::strong_ordering::equal) {
        return cmp;
    }
    // SemVer 2.0 §11.3: a normal version has higher precedence than a pre-release version.
    if (pre.empty() && other.pre.empty()) {
        return std::strong_ordering::equal;
    }
    if (pre.empty()) {
        return std::strong_ordering::greater;
    }
    if (other.pre.empty()) {
        return std::strong_ordering::less;
    }
    const std::size_t count = std::min(pre.size(), other.pre.size());
    for (std::size_t i = 0; i < count; ++i) {
        if (const auto cmp = pre[i] <=> other.pre[i]; cmp != std::strong_ordering::equal) {
            return cmp;
        }
    }
    return pre.size() <=> other.pre.size();
}

bool Version::operator==(const Version& other) const noexcept {
    return (*this <=> other) == std::strong_ordering::equal;
}

Version Version::lowest_prerelease(std::uint64_t maj, std::uint64_t min, std::uint64_t pat) {
    return Version{
        .major = maj,
        .minor = min,
        .patch = pat,
        .pre = {PreId{.is_numeric = true, .num = 0, .text = {}}},
        .build = {},
    };
}

std::expected<Version, std::string> parse_version(std::string_view input) {
    if (input.empty()) {
        return std::unexpected("empty version string");
    }

    Version ver;
    std::string_view core_and_pre = input;
    if (const auto plus = core_and_pre.find('+'); plus != std::string_view::npos) {
        auto build_res = parse_build_metadata(core_and_pre.substr(plus + 1));
        if (!build_res) {
            return std::unexpected(build_res.error());
        }
        ver.build = std::move(*build_res);
        core_and_pre = core_and_pre.substr(0, plus);
    }

    std::string_view core = core_and_pre;
    if (const auto dash = core_and_pre.find('-'); dash != std::string_view::npos) {
        auto pre_res = parse_prerelease(core_and_pre.substr(dash + 1));
        if (!pre_res) {
            return std::unexpected(pre_res.error());
        }
        ver.pre = std::move(*pre_res);
        core = core_and_pre.substr(0, dash);
    }

    const auto dot1 = core.find('.');
    if (dot1 == std::string_view::npos) {
        return std::unexpected(std::format("expected MAJOR.MINOR.PATCH in '{}'", input));
    }
    const auto dot2 = core.find('.', dot1 + 1);
    if (dot2 == std::string_view::npos) {
        return std::unexpected(std::format("expected MAJOR.MINOR.PATCH in '{}'", input));
    }
    if (core.find('.', dot2 + 1) != std::string_view::npos) {
        return std::unexpected(std::format("too many dot-separated numbers in '{}'", input));
    }

    auto maj = parse_u64_strict(core.substr(0, dot1), "major");
    if (!maj) {
        return std::unexpected(maj.error());
    }
    auto min = parse_u64_strict(core.substr(dot1 + 1, dot2 - dot1 - 1), "minor");
    if (!min) {
        return std::unexpected(min.error());
    }
    auto pat = parse_u64_strict(core.substr(dot2 + 1), "patch");
    if (!pat) {
        return std::unexpected(pat.error());
    }

    ver.major = *maj;
    ver.minor = *min;
    ver.patch = *pat;
    return ver;
}

std::string to_string(const Version& v) {
    return v.to_string();
}

// ---------------------------------------------------------------------------
// Bound & VersionSet
// ---------------------------------------------------------------------------

Bound Bound::included(Version v) {
    return Bound{BoundKind::Included, strip_build(std::move(v))};
}

Bound Bound::excluded(Version v) {
    return Bound{BoundKind::Excluded, strip_build(std::move(v))};
}

bool Bound::operator==(const Bound& other) const noexcept {
    if (kind != other.kind) {
        return false;
    }
    if (kind == BoundKind::Unbounded) {
        return true;
    }
    return ver == other.ver;
}

VersionSet VersionSet::any() {
    return VersionSet{.intervals = {Interval{Bound::unbounded(), Bound::unbounded()}}};
}

VersionSet VersionSet::singleton(const Version& v) {
    Version clean = strip_build(v);
    return VersionSet{.intervals = {Interval{Bound::included(clean), Bound::included(clean)}}};
}

VersionSet VersionSet::range(Bound lo, Bound hi) {
    if (lo.kind != BoundKind::Unbounded) {
        lo.ver = strip_build(std::move(lo.ver));
    } else {
        lo.ver = Version{};
    }
    if (hi.kind != BoundKind::Unbounded) {
        hi.ver = strip_build(std::move(hi.ver));
    } else {
        hi.ver = Version{};
    }
    if (is_empty_interval(lo, hi)) {
        return empty();
    }
    return VersionSet{.intervals = {Interval{std::move(lo), std::move(hi)}}};
}

bool VersionSet::is_any() const noexcept {
    return intervals.size() == 1 && intervals[0].lo.kind == BoundKind::Unbounded &&
           intervals[0].hi.kind == BoundKind::Unbounded;
}

VersionSet VersionSet::union_with(const VersionSet& other) const {
    if (is_empty()) {
        return other;
    }
    if (other.is_empty()) {
        return *this;
    }

    VersionSet result;
    result.intervals.reserve(intervals.size() + other.intervals.size());

    auto append = [&result](const Interval& next) {
        if (result.intervals.empty()) {
            result.intervals.push_back(next);
            return;
        }
        auto& back = result.intervals.back();
        if (intervals_touch_or_overlap(back, next)) {
            if (compare_hi(next.hi, back.hi) > 0) {
                back.hi = next.hi;
            }
        } else {
            result.intervals.push_back(next);
        }
    };

    std::size_t i = 0;
    std::size_t j = 0;
    while (i < intervals.size() && j < other.intervals.size()) {
        if (compare_lo(intervals[i].lo, other.intervals[j].lo) <= 0) {
            append(intervals[i]);
            ++i;
        } else {
            append(other.intervals[j]);
            ++j;
        }
    }
    while (i < intervals.size()) {
        append(intervals[i]);
        ++i;
    }
    while (j < other.intervals.size()) {
        append(other.intervals[j]);
        ++j;
    }
    return result;
}

VersionSet VersionSet::intersect(const VersionSet& other) const {
    if (is_empty() || other.is_empty()) {
        return empty();
    }

    VersionSet result;
    std::size_t i = 0;
    std::size_t j = 0;
    while (i < intervals.size() && j < other.intervals.size()) {
        const auto& a = intervals[i];
        const auto& b = other.intervals[j];

        const Bound& lo = (compare_lo(a.lo, b.lo) >= 0) ? a.lo : b.lo;
        const Bound& hi = (compare_hi(a.hi, b.hi) <= 0) ? a.hi : b.hi;
        if (!is_empty_interval(lo, hi)) {
            result.intervals.push_back(Interval{lo, hi});
        }

        if (compare_hi(a.hi, b.hi) <= 0) {
            ++i;
        } else {
            ++j;
        }
    }
    return result;
}

VersionSet VersionSet::complement() const {
    if (is_empty()) {
        return any();
    }

    VersionSet result;
    result.intervals.reserve(intervals.size() + 1);

    if (intervals.front().lo.kind != BoundKind::Unbounded) {
        result.intervals.push_back(Interval{Bound::unbounded(), flip_bound(intervals.front().lo)});
    }
    for (std::size_t i = 0; i + 1 < intervals.size(); ++i) {
        result.intervals.push_back(
            Interval{flip_bound(intervals[i].hi), flip_bound(intervals[i + 1].lo)});
    }
    if (intervals.back().hi.kind != BoundKind::Unbounded) {
        result.intervals.push_back(Interval{flip_bound(intervals.back().hi), Bound::unbounded()});
    }
    return result;
}

VersionSet VersionSet::difference(const VersionSet& other) const {
    return intersect(other.complement());
}

bool VersionSet::is_subset_of(const VersionSet& other) const {
    return intersect(other.complement()).is_empty();
}

bool VersionSet::is_disjoint(const VersionSet& other) const {
    return intersect(other).is_empty();
}

bool VersionSet::contains(const Version& v) const {
    if (intervals.empty()) {
        return false;
    }
    const auto it =
        std::lower_bound(intervals.begin(), intervals.end(), v, interval_strictly_below);
    if (it == intervals.end()) {
        return false;
    }
    if (it->lo.kind == BoundKind::Unbounded) {
        return true;
    }
    const auto cmp = it->lo.ver <=> v;
    if (cmp < 0) {
        return true;
    }
    return cmp == 0 && it->lo.kind == BoundKind::Included;
}

std::string VersionSet::to_string() const {
    if (intervals.empty()) {
        return "<empty>";
    }
    std::string out;
    for (std::size_t i = 0; i < intervals.size(); ++i) {
        if (i > 0) {
            out += " || ";
        }
        out += format_interval(intervals[i]);
    }
    return out;
}

std::string to_string(const VersionSet& set) {
    return set.to_string();
}

// ---------------------------------------------------------------------------
// Comparator & VersionReq
// ---------------------------------------------------------------------------

VersionSet Comparator::to_version_set() const {
    switch (op) {
    case ComparatorOp::Wildcard: {
        if (!major.has_value()) {
            return VersionSet::any();
        }
        if (!minor.has_value()) {
            return VersionSet::range(Bound::included(Version{*major, 0, 0, {}, {}}),
                                     upper_next_major(*major));
        }
        return VersionSet::range(Bound::included(Version{*major, *minor, 0, {}, {}}),
                                 upper_next_minor(*major, *minor));
    }
    case ComparatorOp::Caret: {
        const auto maj = major.value_or(0);
        if (!minor.has_value()) {
            return VersionSet::range(Bound::included(Version{maj, 0, 0, {}, {}}),
                                     upper_next_major(maj));
        }
        const auto min = *minor;
        if (!patch.has_value()) {
            const Bound hi = (maj > 0) ? upper_next_major(maj) : upper_next_minor(maj, min);
            return VersionSet::range(Bound::included(Version{maj, min, 0, {}, {}}), hi);
        }
        const auto pat = *patch;
        const Version lo_ver{maj, min, pat, pre, {}};
        Bound hi;
        if (maj > 0) {
            hi = upper_next_major(maj);
        } else if (min > 0) {
            hi = upper_next_minor(maj, min);
        } else {
            hi = upper_next_patch(maj, min, pat);
        }
        return VersionSet::range(Bound::included(lo_ver), hi);
    }
    case ComparatorOp::Tilde: {
        const auto maj = major.value_or(0);
        if (!minor.has_value()) {
            return VersionSet::range(Bound::included(Version{maj, 0, 0, {}, {}}),
                                     upper_next_major(maj));
        }
        const auto min = *minor;
        const auto pat = patch.value_or(0);
        const Version lo_ver{maj, min, pat, pre, {}};
        return VersionSet::range(Bound::included(lo_ver), upper_next_minor(maj, min));
    }
    case ComparatorOp::Exact: {
        const auto maj = major.value_or(0);
        if (!minor.has_value()) {
            return VersionSet::range(Bound::included(Version{maj, 0, 0, {}, {}}),
                                     upper_next_major(maj));
        }
        const auto min = *minor;
        if (!patch.has_value()) {
            return VersionSet::range(Bound::included(Version{maj, min, 0, {}, {}}),
                                     upper_next_minor(maj, min));
        }
        return VersionSet::singleton(Version{maj, min, *patch, pre, {}});
    }
    case ComparatorOp::GreaterEq: {
        const auto maj = major.value_or(0);
        const auto min = minor.value_or(0);
        const auto pat = patch.value_or(0);
        return VersionSet::range(Bound::included(Version{maj, min, pat, pre, {}}),
                                 Bound::unbounded());
    }
    case ComparatorOp::Greater: {
        const auto maj = major.value_or(0);
        if (!minor.has_value()) {
            return VersionSet::range(lower_next_major(maj), Bound::unbounded());
        }
        const auto min = *minor;
        if (!patch.has_value()) {
            return VersionSet::range(lower_next_minor(maj, min), Bound::unbounded());
        }
        return VersionSet::range(Bound::excluded(Version{maj, min, *patch, pre, {}}),
                                 Bound::unbounded());
    }
    case ComparatorOp::Less: {
        const auto maj = major.value_or(0);
        if (!minor.has_value()) {
            return VersionSet::range(Bound::unbounded(),
                                     Bound::excluded(Version::lowest_prerelease(maj, 0, 0)));
        }
        const auto min = *minor;
        if (!patch.has_value()) {
            return VersionSet::range(Bound::unbounded(),
                                     Bound::excluded(Version::lowest_prerelease(maj, min, 0)));
        }
        if (pre.empty()) {
            return VersionSet::range(Bound::unbounded(),
                                     Bound::excluded(Version::lowest_prerelease(maj, min, *patch)));
        }
        return VersionSet::range(Bound::unbounded(),
                                 Bound::excluded(Version{maj, min, *patch, pre, {}}));
    }
    case ComparatorOp::LessEq: {
        const auto maj = major.value_or(0);
        if (!minor.has_value()) {
            return VersionSet::range(Bound::unbounded(), upper_next_major(maj));
        }
        const auto min = *minor;
        if (!patch.has_value()) {
            return VersionSet::range(Bound::unbounded(), upper_next_minor(maj, min));
        }
        return VersionSet::range(Bound::unbounded(),
                                 Bound::included(Version{maj, min, *patch, pre, {}}));
    }
    }
    return VersionSet::empty();
}

std::string Comparator::to_string() const {
    if (op == ComparatorOp::Wildcard) {
        if (!major.has_value()) {
            return "*";
        }
        if (!minor.has_value()) {
            return std::format("{}.*", *major);
        }
        return std::format("{}.{}.*", *major, *minor);
    }

    std::string out;
    switch (op) {
    case ComparatorOp::Caret:
        out = "^";
        break;
    case ComparatorOp::Tilde:
        out = "~";
        break;
    case ComparatorOp::Exact:
        out = "=";
        break;
    case ComparatorOp::Greater:
        out = ">";
        break;
    case ComparatorOp::GreaterEq:
        out = ">=";
        break;
    case ComparatorOp::Less:
        out = "<";
        break;
    case ComparatorOp::LessEq:
        out = "<=";
        break;
    case ComparatorOp::Wildcard:
        break;
    }

    out += std::to_string(major.value_or(0));
    if (minor.has_value()) {
        out += std::format(".{}", *minor);
    }
    if (patch.has_value()) {
        out += std::format(".{}", *patch);
    }
    if (!pre.empty()) {
        out.push_back('-');
        for (std::size_t i = 0; i < pre.size(); ++i) {
            if (i > 0) {
                out.push_back('.');
            }
            out += pre[i].to_string();
        }
    }
    return out;
}

VersionSet VersionReq::to_version_set() const {
    VersionSet acc = VersionSet::any();
    for (const auto& comp : comparators) {
        acc = acc.intersect(comp.to_version_set());
    }
    return acc;
}

VersionSet VersionReq::to_version_set_for_candidates(std::span<const Version> candidates) const {
    VersionSet acc = to_version_set();
    for (const Version& v : candidates) {
        if (v.is_prerelease() && acc.contains(v) && !matches(v)) {
            acc = acc.intersect(VersionSet::singleton(v).complement());
        }
    }
    return acc;
}

bool VersionReq::matches(const Version& v) const {
    if (!to_version_set().contains(v)) {
        return false;
    }
    if (!v.is_prerelease()) {
        return true;
    }
    // Cargo pre-release rule: a pre-release version only matches if at least one comparator
    // specifies a pre-release tag on the exact same (major, minor, patch) triple.
    for (const auto& comp : comparators) {
        if (!comp.pre.empty() && comp.major == v.major && comp.minor == v.minor &&
            comp.patch == v.patch) {
            return true;
        }
    }
    return false;
}

std::string VersionReq::to_string() const {
    if (comparators.empty()) {
        return "*";
    }
    std::string out;
    for (std::size_t i = 0; i < comparators.size(); ++i) {
        if (i > 0) {
            out += ", ";
        }
        out += comparators[i].to_string();
    }
    return out;
}

std::expected<VersionReq, std::string> parse_version_req(std::string_view input) {
    const auto trimmed = trim_ascii(input);
    if (trimmed.empty()) {
        return std::unexpected("empty version requirement");
    }

    VersionReq req;
    std::size_t pos = 0;
    while (true) {
        const auto comma = trimmed.find(',', pos);
        const auto segment = (comma == std::string_view::npos) ? trimmed.substr(pos)
                                                               : trimmed.substr(pos, comma - pos);
        auto comp = parse_single_comparator(segment);
        if (!comp) {
            return std::unexpected(comp.error());
        }
        req.comparators.push_back(std::move(*comp));
        if (comma == std::string_view::npos) {
            break;
        }
        pos = comma + 1;
    }
    return req;
}

} // namespace argo::semver
