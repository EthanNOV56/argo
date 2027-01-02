module;

#if defined(_WIN32) &&                                                                             \
    (defined(_M_X64) || defined(_M_IX86) || defined(__x86_64__) || defined(__i386__))
#include <intrin.h>
#endif

export module argo.build.bench_baseline;

import std;
import argo.fs;
import argo.json;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.build.bench_baseline`)
// Benchmark baseline persistence, host provenance capture, regression delta
// comparison, and human-readable / JSON report formatting.
// ---------------------------------------------------------------------------

export namespace argo::build {

struct BenchProvenance {
    std::string cpu_model = {};
    std::string pin_cpus = {};
    std::string compiler = {};
    std::string lto = {};
    std::string pgo = {};
    std::string profile = "release";
    std::string timestamp = {};
};

struct BenchBaselineEntry {
    std::string package = {};
    std::string name = {};
    double median_seconds = 0.0;
    double min_seconds = 0.0;
    double max_seconds = 0.0;
    std::size_t repeat = 1;
};

struct BenchBaseline {
    std::string name = {};
    BenchProvenance provenance = {};
    std::vector<BenchBaselineEntry> entries = {};
};

struct BenchDeltaRow {
    std::string package = {};
    std::string name = {};
    std::optional<double> baseline_seconds = std::nullopt;
    double current_seconds = 0.0;
    std::optional<double> pct_change = std::nullopt;
    std::string status = {}; /* "PASS" | "REGRESS" | "IMPROVED" | "NEW" */
};

struct BenchComparisonReport {
    std::string baseline_name = {};
    double threshold_pct = 5.0;
    std::vector<std::string> provenance_warnings = {};
    std::vector<BenchDeltaRow> rows = {};
    std::size_t regressions = 0;
};

// Validates that `name` is non-empty, contains only `[A-Za-z0-9._-]`, and
// rejects `.`, `..`, and any path traversal characters.
[[nodiscard]] std::expected<void, std::string> validate_baseline_name(std::string_view name);

// Captures current benchmark provenance, detecting the CPU model name without
// spawning a subprocess (via `__cpuid` on Windows x86/x64 and `/proc/cpuinfo`
// on Linux; falls back to `"unknown"`).
[[nodiscard]] BenchProvenance collect_bench_provenance(std::string_view pin_cpus,
                                                       std::string_view compiler,
                                                       std::string_view lto, std::string_view pgo,
                                                       std::string_view profile = "release");

// Persists `baseline` as pretty-printed JSON at `<baseline_dir>/<name>.json`.
[[nodiscard]] std::expected<std::filesystem::path, std::string>
save_bench_baseline(const std::filesystem::path& baseline_dir, const BenchBaseline& baseline);

// Loads and validates a saved baseline from `<baseline_dir>/<name>.json`.
[[nodiscard]] std::expected<BenchBaseline, std::string>
load_bench_baseline(const std::filesystem::path& baseline_dir, std::string_view name);

// Compares `current` benchmark measurements against `saved`, checking provenance
// drift and classifying each benchmark as PASS / REGRESS / IMPROVED / NEW.
[[nodiscard]] BenchComparisonReport compare_bench_baseline(const BenchBaseline& saved,
                                                           const BenchBaseline& current,
                                                           double threshold_pct = 5.0);

// Formats a benchmark comparison report as an aligned terminal table.
[[nodiscard]] std::string format_bench_comparison_text(const BenchComparisonReport& report);

// Formats a benchmark comparison report as deterministic pretty-printed JSON.
[[nodiscard]] std::string format_bench_comparison_json(const BenchComparisonReport& report);

} // namespace argo::build

// ---------------------------------------------------------------------------
// Implementations
// ---------------------------------------------------------------------------

namespace argo::build {

namespace {

[[nodiscard]] std::string_view trim_ascii(std::string_view s) noexcept {
    while (!s.empty() &&
           (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n')) {
        s.remove_prefix(1);
    }
    while (!s.empty() &&
           (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) {
        s.remove_suffix(1);
    }
    return s;
}

[[nodiscard]] std::string current_utc_timestamp() {
    const auto now = std::chrono::system_clock::now();
    const auto secs = std::chrono::floor<std::chrono::seconds>(now);
    return std::format("{:%Y-%m-%dT%H:%M:%SZ}", secs);
}

[[nodiscard]] std::string detect_cpu_model() {
#if defined(_WIN32) &&                                                                             \
    (defined(_M_X64) || defined(_M_IX86) || defined(__x86_64__) || defined(__i386__))
    int info[4] = {0, 0, 0, 0};
    __cpuid(info, static_cast<int>(0x80000000u));
    const auto max_ext_leaf = static_cast<std::uint32_t>(info[0]);
    if (max_ext_leaf < 0x80000004u) {
        return "unknown";
    }

    char brand[49] = {};
    for (std::uint32_t i = 0; i < 3; ++i) {
        int regs[4] = {0, 0, 0, 0};
        __cpuid(regs, static_cast<int>(0x80000002u + i));
        std::memcpy(brand + (static_cast<std::size_t>(i) * 16u), regs, 16u);
    }
    brand[48] = '\0';

    const std::string_view trimmed = trim_ascii(std::string_view(brand));
    std::string cleaned;
    cleaned.reserve(trimmed.size());
    bool prev_ws = false;
    for (const char c : trimmed) {
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            if (!prev_ws) {
                cleaned.push_back(' ');
                prev_ws = true;
            }
        } else {
            cleaned.push_back(c);
            prev_ws = false;
        }
    }
    return cleaned.empty() ? std::string("unknown") : cleaned;
#else
    std::ifstream in("/proc/cpuinfo", std::ios::binary);
    if (!in) {
        return "unknown";
    }
    std::string line;
    while (std::getline(in, line)) {
        const std::string_view sv(line);
        const std::size_t colon = sv.find(':');
        if (colon == std::string_view::npos) {
            continue;
        }
        const std::string_view key = trim_ascii(sv.substr(0, colon));
        if (key == "model name") {
            const std::string_view val = trim_ascii(sv.substr(colon + 1));
            if (!val.empty()) {
                return std::string(val);
            }
        }
    }
    return "unknown";
#endif
}

[[nodiscard]] std::string display_or_unset(std::string_view value,
                                           std::string_view fallback = "(unset)") {
    return value.empty() ? std::string(fallback) : std::string(value);
}

[[nodiscard]] std::string format_duration_short(double seconds) {
    if (!std::isfinite(seconds) || seconds < 0.0) {
        return "n/a";
    }
    if (seconds == 0.0) {
        return "0.000 ms";
    }
    if (seconds >= 1.0) {
        return std::format("{:.4f} s", seconds);
    }
    if (seconds >= 1e-3) {
        return std::format("{:.3f} ms", seconds * 1e3);
    }
    if (seconds >= 1e-6) {
        return std::format("{:.3f} us", seconds * 1e6);
    }
    return std::format("{:.1f} ns", seconds * 1e9);
}

[[nodiscard]] std::string format_bench_label(const BenchDeltaRow& row) {
    if (row.package.empty()) {
        return row.name;
    }
    return std::format("{}::{}", row.package, row.name);
}

[[nodiscard]] std::string read_optional_string(const argo::json::JsonValue& obj,
                                               std::string_view key,
                                               std::string_view fallback = "") {
    if (const auto* val = obj.find(key)) {
        if (const auto* s = val->as_string()) {
            return *s;
        }
    }
    return std::string(fallback);
}

} // namespace

std::expected<void, std::string> validate_baseline_name(std::string_view name) {
    if (name.empty()) {
        return std::unexpected("baseline name cannot be empty");
    }
    if (name == "." || name == "..") {
        return std::unexpected(
            std::format("invalid baseline name '{}': '.' and '..' are not allowed", name));
    }
    for (const char c : name) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
        if (!ok) {
            return std::unexpected(
                std::format("invalid baseline name '{}': only [A-Za-z0-9._-] characters are "
                            "allowed",
                            name));
        }
    }
    return {};
}

BenchProvenance collect_bench_provenance(std::string_view pin_cpus, std::string_view compiler,
                                         std::string_view lto, std::string_view pgo,
                                         std::string_view profile) {
    BenchProvenance prov;
    prov.cpu_model = detect_cpu_model();
    prov.pin_cpus = std::string(pin_cpus);
    prov.compiler = std::string(compiler);
    prov.lto = std::string(lto);
    prov.pgo = std::string(pgo);
    prov.profile = std::string(profile);
    prov.timestamp = current_utc_timestamp();
    return prov;
}

std::expected<std::filesystem::path, std::string>
save_bench_baseline(const std::filesystem::path& baseline_dir, const BenchBaseline& baseline) {
    if (auto valid = validate_baseline_name(baseline.name); !valid) {
        return std::unexpected(std::move(valid.error()));
    }
    if (auto mk = argo::fs::create_directories(baseline_dir); !mk) {
        return std::unexpected(std::move(mk.error()));
    }

    argo::json::JsonValue::Object prov_obj;
    prov_obj.emplace("cpu_model", argo::json::JsonValue{baseline.provenance.cpu_model});
    prov_obj.emplace("pin_cpus", argo::json::JsonValue{baseline.provenance.pin_cpus});
    prov_obj.emplace("compiler", argo::json::JsonValue{baseline.provenance.compiler});
    prov_obj.emplace("lto", argo::json::JsonValue{baseline.provenance.lto});
    prov_obj.emplace("pgo", argo::json::JsonValue{baseline.provenance.pgo});
    prov_obj.emplace("profile", argo::json::JsonValue{baseline.provenance.profile});
    prov_obj.emplace("timestamp", argo::json::JsonValue{baseline.provenance.timestamp});

    argo::json::JsonValue::Array entries_arr;
    entries_arr.reserve(baseline.entries.size());
    for (const auto& entry : baseline.entries) {
        argo::json::JsonValue::Object item;
        item.emplace("package", argo::json::JsonValue{entry.package});
        item.emplace("name", argo::json::JsonValue{entry.name});
        item.emplace("median_seconds", argo::json::JsonValue{entry.median_seconds});
        item.emplace("min_seconds", argo::json::JsonValue{entry.min_seconds});
        item.emplace("max_seconds", argo::json::JsonValue{entry.max_seconds});
        item.emplace("repeat", argo::json::JsonValue{static_cast<std::int64_t>(entry.repeat)});
        entries_arr.emplace_back(std::move(item));
    }

    argo::json::JsonValue::Object root;
    root.emplace("schema_version", argo::json::JsonValue{1});
    root.emplace("name", argo::json::JsonValue{baseline.name});
    root.emplace("provenance", argo::json::JsonValue{std::move(prov_obj)});
    root.emplace("entries", argo::json::JsonValue{std::move(entries_arr)});

    const std::string encoded =
        argo::json::serialize_json(argo::json::JsonValue{std::move(root)}, /*pretty=*/true) + "\n";

    const auto out_path = baseline_dir / (baseline.name + ".json");
    if (auto w = argo::fs::write_text_file_atomic(out_path, encoded); !w) {
        return std::unexpected(std::move(w.error()));
    }
    return out_path;
}

std::expected<BenchBaseline, std::string>
load_bench_baseline(const std::filesystem::path& baseline_dir, std::string_view name) {
    if (auto valid = validate_baseline_name(name); !valid) {
        return std::unexpected(std::move(valid.error()));
    }

    const auto in_path = baseline_dir / (std::string(name) + ".json");
    const auto text = argo::fs::read_text_file(in_path);
    if (!text) {
        return std::unexpected(std::format("failed to load baseline '{}' from '{}': {}", name,
                                           in_path.string(), text.error()));
    }

    const auto parsed = argo::json::parse_json(*text);
    if (!parsed) {
        return std::unexpected(std::format("failed to parse baseline '{}': {}", in_path.string(),
                                           parsed.error()));
    }
    if (!parsed->is_object()) {
        return std::unexpected(
            std::format("invalid baseline '{}': root must be a JSON object", in_path.string()));
    }

    BenchBaseline baseline;
    baseline.name = read_optional_string(*parsed, "name", name);

    if (const auto* prov_val = parsed->find("provenance")) {
        if (!prov_val->is_object()) {
            return std::unexpected(std::format(
                "invalid baseline '{}': 'provenance' must be a JSON object", in_path.string()));
        }
        baseline.provenance.cpu_model = read_optional_string(*prov_val, "cpu_model");
        baseline.provenance.pin_cpus = read_optional_string(*prov_val, "pin_cpus");
        baseline.provenance.compiler = read_optional_string(*prov_val, "compiler");
        baseline.provenance.lto = read_optional_string(*prov_val, "lto");
        baseline.provenance.pgo = read_optional_string(*prov_val, "pgo");
        baseline.provenance.profile = read_optional_string(*prov_val, "profile", "release");
        baseline.provenance.timestamp = read_optional_string(*prov_val, "timestamp");
    }

    const auto* entries_val = parsed->find("entries");
    if (entries_val == nullptr || !entries_val->is_array()) {
        return std::unexpected(std::format(
            "invalid baseline '{}': missing or non-array 'entries' field", in_path.string()));
    }

    const auto* entries_arr = entries_val->as_array();
    baseline.entries.reserve(entries_arr->size());
    for (std::size_t idx = 0; idx < entries_arr->size(); ++idx) {
        const auto& elem = (*entries_arr)[idx];
        if (!elem.is_object()) {
            return std::unexpected(std::format(
                "invalid baseline '{}': entries[{}] must be an object", in_path.string(), idx));
        }

        const auto* entry_name_val = elem.find("name");
        if (entry_name_val == nullptr || entry_name_val->as_string() == nullptr) {
            return std::unexpected(
                std::format("invalid baseline '{}': entries[{}] missing string 'name'",
                            in_path.string(), idx));
        }

        const auto* median_val = elem.find("median_seconds");
        const auto median_num = (median_val != nullptr) ? median_val->as_number() : std::nullopt;
        if (!median_num.has_value()) {
            return std::unexpected(
                std::format("invalid baseline '{}': entries[{}] missing numeric 'median_seconds'",
                            in_path.string(), idx));
        }

        BenchBaselineEntry entry;
        entry.package = read_optional_string(elem, "package");
        entry.name = *entry_name_val->as_string();
        entry.median_seconds = *median_num;
        if (const auto* min_val = elem.find("min_seconds");
            min_val != nullptr && min_val->as_number().has_value()) {
            entry.min_seconds = *min_val->as_number();
        } else {
            entry.min_seconds = entry.median_seconds;
        }
        if (const auto* max_val = elem.find("max_seconds");
            max_val != nullptr && max_val->as_number().has_value()) {
            entry.max_seconds = *max_val->as_number();
        } else {
            entry.max_seconds = entry.median_seconds;
        }
        if (const auto* rep_val = elem.find("repeat");
            rep_val != nullptr && rep_val->as_int() != nullptr && *rep_val->as_int() >= 0) {
            entry.repeat = static_cast<std::size_t>(*rep_val->as_int());
        } else {
            entry.repeat = 1;
        }

        baseline.entries.push_back(std::move(entry));
    }

    return baseline;
}

BenchComparisonReport compare_bench_baseline(const BenchBaseline& saved,
                                             const BenchBaseline& current, double threshold_pct) {
    BenchComparisonReport report;
    report.baseline_name = saved.name;
    report.threshold_pct = threshold_pct;

    if (saved.provenance.cpu_model != current.provenance.cpu_model) {
        report.provenance_warnings.push_back(std::format(
            "cpu_model mismatch (baseline '{}', current '{}'): cross-CPU measurements are not "
            "directly comparable",
            display_or_unset(saved.provenance.cpu_model),
            display_or_unset(current.provenance.cpu_model)));
    }

    if (saved.provenance.pin_cpus != current.provenance.pin_cpus) {
        const bool saved_pinned = !saved.provenance.pin_cpus.empty();
        const bool current_pinned = !current.provenance.pin_cpus.empty();
        if (saved_pinned != current_pinned) {
            report.provenance_warnings.push_back(std::format(
                "pin_cpus mismatch (baseline '{}', current '{}'): pinned vs unpinned runs can "
                "suffer hybrid-CPU P/E-core drift; re-run with matching --pin",
                display_or_unset(saved.provenance.pin_cpus, "unpinned"),
                display_or_unset(current.provenance.pin_cpus, "unpinned")));
        } else {
            report.provenance_warnings.push_back(std::format(
                "pin_cpus mismatch (baseline '{}', current '{}'): different CPU affinity masks "
                "may skew hybrid-CPU / NUMA timings",
                saved.provenance.pin_cpus, current.provenance.pin_cpus));
        }
    }

    if (saved.provenance.compiler != current.provenance.compiler) {
        report.provenance_warnings.push_back(
            std::format("compiler mismatch (baseline '{}', current '{}')",
                        display_or_unset(saved.provenance.compiler),
                        display_or_unset(current.provenance.compiler)));
    }

    if (saved.provenance.lto != current.provenance.lto) {
        report.provenance_warnings.push_back(
            std::format("lto mismatch (baseline '{}', current '{}')",
                        display_or_unset(saved.provenance.lto, "off"),
                        display_or_unset(current.provenance.lto, "off")));
    }

    if (saved.provenance.pgo != current.provenance.pgo) {
        report.provenance_warnings.push_back(
            std::format("pgo mismatch (baseline '{}', current '{}')",
                        display_or_unset(saved.provenance.pgo, "off"),
                        display_or_unset(current.provenance.pgo, "off")));
    }

    using EntryKey = std::pair<std::string_view, std::string_view>;
    std::map<EntryKey, const BenchBaselineEntry*> saved_lookup;
    for (const auto& entry : saved.entries) {
        saved_lookup.insert_or_assign(EntryKey{entry.package, entry.name}, &entry);
    }

    report.rows.reserve(current.entries.size());
    for (const auto& curr : current.entries) {
        BenchDeltaRow row;
        row.package = curr.package;
        row.name = curr.name;
        row.current_seconds = curr.median_seconds;

        const auto it = saved_lookup.find(EntryKey{curr.package, curr.name});
        if (it == saved_lookup.end()) {
            row.baseline_seconds = std::nullopt;
            row.pct_change = std::nullopt;
            row.status = "NEW";
        } else {
            const double base = it->second->median_seconds;
            row.baseline_seconds = base;
            if (base > 0.0) {
                const double pct = ((curr.median_seconds - base) / base) * 100.0;
                row.pct_change = pct;
                if (pct > threshold_pct) {
                    row.status = "REGRESS";
                    ++report.regressions;
                } else if (pct < -threshold_pct) {
                    row.status = "IMPROVED";
                } else {
                    row.status = "PASS";
                }
            } else {
                row.pct_change = std::nullopt;
                row.status = "PASS";
            }
        }

        report.rows.push_back(std::move(row));
    }

    return report;
}

std::string format_bench_comparison_text(const BenchComparisonReport& report) {
    std::string out;
    out += std::format("Benchmark comparison vs baseline '{}' (threshold: {:.2f}%)\n",
                       report.baseline_name, report.threshold_pct);

    for (const auto& warn : report.provenance_warnings) {
        out += std::format("warning: {}\n", warn);
    }

    std::size_t name_width = std::string_view("Benchmark").size();
    for (const auto& row : report.rows) {
        name_width = std::max(name_width, format_bench_label(row).size());
    }
    name_width = std::min<std::size_t>(name_width, 64);

    out += std::format("{:<{}}  {:>12}  {:>12}  {:>9}  {}\n", "Benchmark", name_width, "Baseline",
                       "Current", "Delta", "Status");
    out += std::format("{}  {:-<12}  {:-<12}  {:-<9}  {:-<8}\n", std::string(name_width, '-'), "",
                       "", "", "");

    for (const auto& row : report.rows) {
        const std::string label = format_bench_label(row);
        const std::string base_str =
            row.baseline_seconds ? format_duration_short(*row.baseline_seconds) : "-";
        const std::string curr_str = format_duration_short(row.current_seconds);
        const std::string delta_str =
            row.pct_change ? std::format("{:+.2f}%", *row.pct_change) : "-";
        out += std::format("{:<{}}  {:>12}  {:>12}  {:>9}  {}\n", label, name_width, base_str,
                           curr_str, delta_str, row.status);
    }

    out += std::format("Summary: {} benchmark(s), {} regression(s)\n", report.rows.size(),
                       report.regressions);
    return out;
}

std::string format_bench_comparison_json(const BenchComparisonReport& report) {
    argo::json::JsonValue::Object root;
    root.emplace("schema_version", argo::json::JsonValue{1});
    root.emplace("baseline_name", argo::json::JsonValue{report.baseline_name});
    root.emplace("threshold_pct", argo::json::JsonValue{report.threshold_pct});
    root.emplace("regressions", argo::json::JsonValue{static_cast<std::int64_t>(report.regressions)});

    argo::json::JsonValue::Array warnings_arr;
    warnings_arr.reserve(report.provenance_warnings.size());
    for (const auto& warn : report.provenance_warnings) {
        warnings_arr.emplace_back(warn);
    }
    root.emplace("provenance_warnings", argo::json::JsonValue{std::move(warnings_arr)});

    argo::json::JsonValue::Array rows_arr;
    rows_arr.reserve(report.rows.size());
    for (const auto& row : report.rows) {
        argo::json::JsonValue::Object r;
        r.emplace("package", argo::json::JsonValue{row.package});
        r.emplace("name", argo::json::JsonValue{row.name});
        if (row.baseline_seconds.has_value()) {
            r.emplace("baseline_seconds", argo::json::JsonValue{*row.baseline_seconds});
        } else {
            r.emplace("baseline_seconds", argo::json::JsonValue{nullptr});
        }
        r.emplace("current_seconds", argo::json::JsonValue{row.current_seconds});
        if (row.pct_change.has_value()) {
            r.emplace("pct_change", argo::json::JsonValue{*row.pct_change});
        } else {
            r.emplace("pct_change", argo::json::JsonValue{nullptr});
        }
        r.emplace("status", argo::json::JsonValue{row.status});
        rows_arr.emplace_back(std::move(r));
    }
    root.emplace("rows", argo::json::JsonValue{std::move(rows_arr)});

    return argo::json::serialize_json(argo::json::JsonValue{std::move(root)}, /*pretty=*/true) +
           "\n";
}

} // namespace argo::build
