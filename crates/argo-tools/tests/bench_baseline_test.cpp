import std;
import argo.test;
import argo.fs;
import argo.json;
import argo.build.bench_baseline;

int main() {
    argo::test::Context ctx;

    // 1. validate_baseline_name: valid identifiers vs empty / dot / traversal / invalid chars
    {
        ctx.expect(argo::build::validate_baseline_name("main").has_value(),
                   "simple baseline name is valid");
        ctx.expect(argo::build::validate_baseline_name("v1.2.3-rc_1").has_value(),
                   "alphanumeric with . _ - is valid");
        ctx.expect(!argo::build::validate_baseline_name("").has_value(),
                   "empty baseline name rejected");
        ctx.expect(!argo::build::validate_baseline_name(".").has_value(), "'.' rejected");
        ctx.expect(!argo::build::validate_baseline_name("..").has_value(), "'..' rejected");
        ctx.expect(!argo::build::validate_baseline_name("../escape").has_value(),
                   "relative path traversal rejected");
        ctx.expect(!argo::build::validate_baseline_name("dir/name").has_value(),
                   "forward slash rejected");
        ctx.expect(!argo::build::validate_baseline_name("dir\\name").has_value(),
                   "backslash rejected");
        ctx.expect(!argo::build::validate_baseline_name("has space").has_value(),
                   "spaces rejected");
    }

    // 2. collect_bench_provenance populates metadata without spawning subprocesses
    {
        const auto prov = argo::build::collect_bench_provenance("0-3", "clang++-21", "thin", "use",
                                                                "release");
        ctx.expect(!prov.cpu_model.empty(), "cpu_model is non-empty");
#if defined(_WIN32) &&                                                                             \
    (defined(_M_X64) || defined(_M_IX86) || defined(__x86_64__) || defined(__i386__))
        ctx.expect(prov.cpu_model != "unknown",
                   "Windows x86/x64 detect_cpu_model returns real CPU brand string");
        ctx.expect(prov.cpu_model.front() != ' ' && prov.cpu_model.back() != ' ',
                   "Windows cpu_model has no leading or trailing whitespace");
        ctx.expect(prov.cpu_model.find("  ") == std::string::npos,
                   "Windows cpu_model collapses consecutive internal whitespace");
#endif
        ctx.expect_eq(prov.pin_cpus, std::string("0-3"), "pin_cpus preserved");
        ctx.expect_eq(prov.compiler, std::string("clang++-21"), "compiler preserved");
        ctx.expect_eq(prov.lto, std::string("thin"), "lto preserved");
        ctx.expect_eq(prov.pgo, std::string("use"), "pgo preserved");
        ctx.expect_eq(prov.profile, std::string("release"), "profile preserved");
        ctx.expect(prov.timestamp.ends_with("Z"), "UTC ISO-8601 timestamp ends with Z");
    }

    // 3. save_bench_baseline / load_bench_baseline JSON round-trip
    {
        auto tmp = argo::test::TempDir::create("bench-baseline");
        ctx.expect(tmp.has_value(), "created temp dir");
        if (tmp) {
            const auto baseline_dir = tmp->path() / "baselines";

            argo::build::BenchBaseline orig;
            orig.name = "main-2026";
            orig.provenance.cpu_model = "Test CPU X9";
            orig.provenance.pin_cpus = "0,2";
            orig.provenance.compiler = "clang++-21";
            orig.provenance.lto = "thin";
            orig.provenance.pgo = "off";
            orig.provenance.profile = "release";
            orig.provenance.timestamp = "2026-01-01T00:00:00Z";
            orig.entries = {
                {"core", "parse_json", 0.0125, 0.0120, 0.0131, 5},
                {"core", "resolve_dag", 0.2500, 0.2450, 0.2600, 3},
            };

            const auto saved_path = argo::build::save_bench_baseline(baseline_dir, orig);
            ctx.expect(saved_path.has_value(), "save_bench_baseline succeeds");
            if (saved_path) {
                ctx.expect_eq(saved_path->filename().string(), std::string("main-2026.json"),
                              "saved file uses <name>.json");
            }

            const auto loaded = argo::build::load_bench_baseline(baseline_dir, "main-2026");
            ctx.expect(loaded.has_value(), "load_bench_baseline succeeds");
            if (loaded) {
                ctx.expect_eq(loaded->name, orig.name, "round-trip baseline name");
                ctx.expect_eq(loaded->provenance.cpu_model, orig.provenance.cpu_model,
                              "round-trip cpu_model");
                ctx.expect_eq(loaded->provenance.pin_cpus, orig.provenance.pin_cpus,
                              "round-trip pin_cpus");
                ctx.expect_eq(loaded->provenance.compiler, orig.provenance.compiler,
                              "round-trip compiler");
                ctx.expect_eq(loaded->provenance.lto, orig.provenance.lto, "round-trip lto");
                ctx.expect_eq(loaded->provenance.pgo, orig.provenance.pgo, "round-trip pgo");
                ctx.expect_eq(loaded->provenance.profile, orig.provenance.profile,
                              "round-trip profile");
                ctx.expect_eq(loaded->provenance.timestamp, orig.provenance.timestamp,
                              "round-trip timestamp");
                ctx.expect_eq(loaded->entries.size(), std::size_t{2}, "round-trip entry count");
                if (loaded->entries.size() == 2) {
                    ctx.expect_eq(loaded->entries[0].package, std::string("core"),
                                  "entry[0].package");
                    ctx.expect_eq(loaded->entries[0].name, std::string("parse_json"),
                                  "entry[0].name");
                    ctx.expect(std::abs(loaded->entries[0].median_seconds - 0.0125) < 1e-9,
                               "entry[0].median_seconds");
                    ctx.expect(std::abs(loaded->entries[0].min_seconds - 0.0120) < 1e-9,
                               "entry[0].min_seconds");
                    ctx.expect(std::abs(loaded->entries[0].max_seconds - 0.0131) < 1e-9,
                               "entry[0].max_seconds");
                    ctx.expect_eq(loaded->entries[0].repeat, std::size_t{5}, "entry[0].repeat");
                }
            }

            // Reject invalid names on save/load and missing baseline on load
            argo::build::BenchBaseline bad_name = orig;
            bad_name.name = "../bad";
            ctx.expect(!argo::build::save_bench_baseline(baseline_dir, bad_name).has_value(),
                       "save rejects path traversal name");
            ctx.expect(!argo::build::load_bench_baseline(baseline_dir, "../bad").has_value(),
                       "load rejects path traversal name");
            ctx.expect(!argo::build::load_bench_baseline(baseline_dir, "does-not-exist").has_value(),
                       "load fails cleanly when baseline file is missing");
        }
    }

    // 4. compare_bench_baseline: PASS / REGRESS / IMPROVED / NEW + provenance warnings
    {
        argo::build::BenchBaseline saved;
        saved.name = "v1";
        saved.provenance.cpu_model = "CPU Model A";
        saved.provenance.pin_cpus = "0";
        saved.provenance.compiler = "clang++-21";
        saved.provenance.lto = "thin";
        saved.provenance.pgo = "off";
        saved.entries = {
            {"pkg", "steady", 1.00, 0.99, 1.01, 5},
            {"pkg", "slower", 1.00, 0.99, 1.01, 5},
            {"pkg", "faster", 1.00, 0.99, 1.01, 5},
        };

        argo::build::BenchBaseline current;
        current.name = "current";
        current.provenance.cpu_model = "CPU Model B";
        current.provenance.pin_cpus = ""; // unpinned vs pinned -> hybrid-CPU warning
        current.provenance.compiler = "clang++-21";
        current.provenance.lto = "full";
        current.provenance.pgo = "off";
        current.entries = {
            {"pkg", "steady", 1.03, 1.02, 1.04, 5}, // +3.0% -> PASS (threshold 5%)
            {"pkg", "slower", 1.12, 1.10, 1.14, 5}, // +12.0% -> REGRESS
            {"pkg", "faster", 0.85, 0.84, 0.86, 5}, // -15.0% -> IMPROVED
            {"pkg", "brand_new", 0.50, 0.49, 0.51, 5},
        };

        const auto report = argo::build::compare_bench_baseline(saved, current, 5.0);
        ctx.expect_eq(report.baseline_name, std::string("v1"), "baseline_name copied");
        ctx.expect_eq(report.regressions, std::size_t{1}, "1 regression detected");
        ctx.expect_eq(report.rows.size(), std::size_t{4}, "4 delta rows produced");

        // Provenance warnings should flag cpu_model, pin_cpus (hybrid-CPU drift), and lto
        ctx.expect_eq(report.provenance_warnings.size(), std::size_t{3},
                      "3 provenance warnings emitted for cpu_model, pin_cpus, and lto");
        bool has_cpu_warn = false;
        bool has_pin_warn = false;
        bool has_lto_warn = false;
        for (const auto& w : report.provenance_warnings) {
            if (w.find("cpu_model") != std::string::npos) {
                has_cpu_warn = true;
            }
            if (w.find("pin_cpus") != std::string::npos &&
                w.find("hybrid-CPU") != std::string::npos) {
                has_pin_warn = true;
            }
            if (w.find("lto") != std::string::npos) {
                has_lto_warn = true;
            }
        }
        ctx.expect(has_cpu_warn, "cpu_model provenance warning emitted");
        ctx.expect(has_pin_warn, "pin_cpus hybrid-CPU drift warning emitted");
        ctx.expect(has_lto_warn, "lto provenance warning emitted");

        if (report.rows.size() == 4) {
            ctx.expect_eq(report.rows[0].status, std::string("PASS"), "steady is PASS");
            ctx.expect(report.rows[0].pct_change.has_value() &&
                           std::abs(*report.rows[0].pct_change - 3.0) < 1e-6,
                       "steady delta == +3.0%");

            ctx.expect_eq(report.rows[1].status, std::string("REGRESS"), "slower is REGRESS");
            ctx.expect(report.rows[1].pct_change.has_value() &&
                           std::abs(*report.rows[1].pct_change - 12.0) < 1e-6,
                       "slower delta == +12.0%");

            ctx.expect_eq(report.rows[2].status, std::string("IMPROVED"), "faster is IMPROVED");
            ctx.expect(report.rows[2].pct_change.has_value() &&
                           std::abs(*report.rows[2].pct_change + 15.0) < 1e-6,
                       "faster delta == -15.0%");

            ctx.expect_eq(report.rows[3].status, std::string("NEW"), "brand_new is NEW");
            ctx.expect(!report.rows[3].baseline_seconds.has_value(),
                       "NEW has no baseline_seconds");
            ctx.expect(!report.rows[3].pct_change.has_value(), "NEW has no pct_change");
        }

        // 5. Text & JSON formatting
        const std::string text = argo::build::format_bench_comparison_text(report);
        ctx.expect(text.find("v1") != std::string::npos, "text output mentions baseline name");
        ctx.expect(text.find("warning:") != std::string::npos,
                   "text output prints provenance warnings");
        ctx.expect(text.find("REGRESS") != std::string::npos, "text output includes REGRESS");
        ctx.expect(text.find("IMPROVED") != std::string::npos, "text output includes IMPROVED");
        ctx.expect(text.find("PASS") != std::string::npos, "text output includes PASS");
        ctx.expect(text.find("NEW") != std::string::npos, "text output includes NEW");
        ctx.expect(text.find("pkg::slower") != std::string::npos,
                   "text output includes qualified benchmark label");

        const std::string json_str = argo::build::format_bench_comparison_json(report);
        const auto parsed = argo::json::parse_json(json_str);
        ctx.expect(parsed.has_value(), "comparison JSON parses cleanly");
        if (parsed) {
            const auto* reg = parsed->find("regressions");
            ctx.expect(reg != nullptr && reg->as_int() != nullptr && *reg->as_int() == 1,
                       "JSON regressions == 1");
            const auto* warns = parsed->find("provenance_warnings");
            ctx.expect(warns != nullptr && warns->is_array() && warns->as_array()->size() == 3,
                       "JSON has 3 provenance_warnings");
            const auto* rows = parsed->find("rows");
            ctx.expect(rows != nullptr && rows->is_array() && rows->as_array()->size() == 4,
                       "JSON has 4 rows");
            if (rows != nullptr && rows->is_array() && rows->as_array()->size() == 4) {
                const auto& new_row = (*rows->as_array())[3];
                const auto* base_v = new_row.find("baseline_seconds");
                ctx.expect(base_v != nullptr && base_v->is_null(),
                           "JSON baseline_seconds is null for NEW row");
            }
        }
    }

    return ctx.summary();
}
