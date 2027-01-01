import std;
import argo.test;
import argo.fs;
import argo.json;
import argo.build.timings;

namespace {

// Independent brute-force recursive reference oracle for longest weighted path in a DAG.
double brute_force_longest_path(std::span<const argo::build::TimingEvent> events) {
    const std::size_t n = events.size();
    if (n == 0) {
        return 0.0;
    }
    std::map<std::string_view, std::size_t> id_to_idx;
    for (std::size_t i = 0; i < n; ++i) {
        id_to_idx.emplace(events[i].id, i);
    }

    std::function<double(std::size_t)> dfs = [&](std::size_t v) -> double {
        double best_pred = 0.0;
        for (const auto& dep : events[v].deps) {
            const auto it = id_to_idx.find(dep);
            if (it != id_to_idx.end()) {
                best_pred = std::max(best_pred, dfs(it->second));
            }
        }
        return best_pred + events[v].duration_ms();
    };

    double ans = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        ans = std::max(ans, dfs(i));
    }
    return ans;
}

} // namespace

int main() {
    argo::test::Context ctx;

    // 1. Empty timing set
    {
        const std::vector<argo::build::TimingEvent> empty;
        const auto cp = argo::build::compute_critical_path(empty);
        ctx.expect_eq(cp.critical_path_ms, 0.0, "empty critical path is 0");
        ctx.expect(cp.path_ids.empty(), "empty path_ids");

        const auto curve = argo::build::compute_concurrency_curve(empty);
        ctx.expect(curve.empty(), "empty concurrency curve");

        const auto [packed, lanes] = argo::build::pack_gantt_lanes(empty);
        ctx.expect(packed.empty() && lanes == 0, "empty lane packing");
    }

    // 2. Diamond DAG critical-path DP check
    {
        // A (10ms) -> B (50ms) -> D (20ms)  => 80ms (critical)
        // A (10ms) -> C (15ms) -> D (20ms)  => 45ms
        // E (30ms, independent)             => 30ms
        const std::vector<argo::build::TimingEvent> events = {
            {"A", "std.pcm", "std", "pcm", 0.0, 10.0, false, {}, 0},
            {"B", "core.pcm", "core", "pcm", 10.0, 60.0, false, {"A"}, 0},
            {"C", "util.pcm", "util", "pcm", 10.0, 25.0, true, {"A"}, 1},
            {"D", "main.o", "app", "cpp", 60.0, 80.0, false, {"B", "C"}, 0},
            {"E", "extra.o", "extra", "cpp", 0.0, 30.0, false, {}, 2},
        };

        const auto cp = argo::build::compute_critical_path(events);
        ctx.expect(std::abs(cp.critical_path_ms - 80.0) < 1e-6, "diamond critical path == 80ms");
        ctx.expect(std::abs(cp.total_wall_ms - 80.0) < 1e-6, "wall time == 80ms");
        ctx.expect_eq(cp.path_ids.size(), std::size_t{3}, "critical path has 3 nodes");
        if (cp.path_ids.size() == 3) {
            ctx.expect_eq(cp.path_ids[0], std::string("A"), "critical[0] == A");
            ctx.expect_eq(cp.path_ids[1], std::string("B"), "critical[1] == B");
            ctx.expect_eq(cp.path_ids[2], std::string("D"), "critical[2] == D");
        }
    }

    // 3. Reference oracle verification across 30 deterministic random DAGs
    {
        std::mt19937 rng(20261230u);
        bool all_matched = true;
        for (int trial = 0; trial < 30; ++trial) {
            const std::size_t n = static_cast<std::size_t>(4 + (trial % 7)); // 4..10 nodes
            std::vector<argo::build::TimingEvent> dag;
            dag.reserve(n);
            for (std::size_t i = 0; i < n; ++i) {
                argo::build::TimingEvent ev;
                ev.id = std::format("u{}", i);
                ev.label = ev.id;
                ev.package = "pkg";
                ev.start_ms = static_cast<double>(i * 10);
                const double dur = static_cast<double>((rng() % 50) + (i % 3 == 0 ? 0 : 1));
                ev.end_ms = ev.start_ms + dur;
                for (std::size_t prev = 0; prev < i; ++prev) {
                    if ((rng() % 100) < 40) {
                        ev.deps.push_back(std::format("u{}", prev));
                    }
                }
                dag.push_back(std::move(ev));
            }
            const double oracle = brute_force_longest_path(dag);
            const auto cp = argo::build::compute_critical_path(dag);
            if (std::abs(oracle - cp.critical_path_ms) > 1e-6) {
                all_matched = false;
                break;
            }
        }
        ctx.expect(all_matched, "critical-path DP matches brute-force oracle on 30 random DAGs");
    }

    // 4. Concurrency sweep-line & exact boundary handoff (no false +1 spike at t=10)
    {
        const std::vector<argo::build::TimingEvent> events = {
            {"e1", "e1", "p", "pcm", 0.0, 10.0, false, {}, 0},
            {"e2", "e2", "p", "pcm", 10.0, 20.0, false, {"e1"}, 0},
            {"e3", "e3", "p", "pcm", 5.0, 15.0, false, {}, 1},
        };
        const auto curve = argo::build::compute_concurrency_curve(events);
        // Expected points: (0,1), (5,2), (10,2), (15,1), (20,0)
        ctx.expect_eq(curve.size(), std::size_t{5}, "5 canonical sweep points");
        if (curve.size() == 5) {
            ctx.expect_eq(curve[0].active, std::size_t{1}, "t=0 -> 1");
            ctx.expect_eq(curve[1].active, std::size_t{2}, "t=5 -> 2");
            ctx.expect_eq(curve[2].active, std::size_t{2}, "t=10 handoff -> 2 (no spike to 3)");
            ctx.expect_eq(curve[3].active, std::size_t{1}, "t=15 -> 1");
            ctx.expect_eq(curve[4].active, std::size_t{0}, "t=20 -> 0");
        }
    }

    // 5. Lane packing: non-overlapping events reuse lane 0; overlapping events get separate lanes
    {
        const std::vector<argo::build::TimingEvent> events = {
            {"a", "a", "p", "pcm", 0.0, 10.0, false, {}, 0},
            {"b", "b", "p", "pcm", 5.0, 15.0, false, {}, 1},
            {"c", "c", "p", "pcm", 10.0, 20.0, false, {}, 0},
        };
        const auto [packed, lane_count] = argo::build::pack_gantt_lanes(events);
        ctx.expect_eq(lane_count, std::size_t{2}, "3 intervals with max overlap 2 use 2 lanes");
        ctx.expect_eq(packed.size(), std::size_t{3}, "3 packed assignments");
        // Verify no two intervals in the same lane overlap.
        bool overlap_found = false;
        for (std::size_t i = 0; i < packed.size(); ++i) {
            for (std::size_t j = i + 1; j < packed.size(); ++j) {
                if (packed[i].lane != packed[j].lane) {
                    continue;
                }
                const auto& ei = events[packed[i].event_index];
                const auto& ej = events[packed[j].event_index];
                if (ei.start_ms < ej.end_ms && ej.start_ms < ei.end_ms) {
                    overlap_found = true;
                }
            }
        }
        ctx.expect(!overlap_found, "no overlapping events share a lane");
    }

    // 6. Thread-safe TimingSink concurrent recording
    {
        argo::build::TimingSink sink;
        auto* sink_ptr = &sink;
        std::vector<std::thread> threads;
        for (int t = 0; t < 4; ++t) {
            threads.emplace_back([sink_ptr, t]() {
                for (int i = 0; i < 25; ++i) {
                    argo::build::TimingEvent ev;
                    ev.id = std::format("t{}_u{}", t, i);
                    ev.label = ev.id;
                    ev.start_ms = static_cast<double>(i);
                    ev.end_ms = static_cast<double>(i + 1);
                    sink_ptr->record(std::move(ev));
                }
            });
        }
        for (auto& th : threads) {
            th.join();
        }
        const auto snap = sink.snapshot();
        ctx.expect_eq(snap.size(), std::size_t{100}, "TimingSink recorded 100 concurrent events");
    }

    // 7. HTML/SVG + JSON rendering, XSS escaping, zero external resources, atomic file writes
    {
        const std::vector<argo::build::TimingEvent> events = {
            {"e1", "<script>alert(\"xss\")</script>", "pkg&Co", "pcm", 0.0, 42.5, false, {}, 0},
            {"e2", "main.cpp", "app's", "cpp", 42.5, 95.0, true, {"e1"}, 1},
        };
        argo::build::TimingMetadata meta;
        meta.profile = "release";
        meta.toolchain = "clang";
        meta.jobs = 8;
        meta.generated_at = "2026-12-30T00:00:00Z";
        meta.cas_hits = 1;
        meta.cas_misses = 1;

        const std::string html = argo::build::render_timings_html(events, meta);
        ctx.expect(html.find("<!DOCTYPE html>") != std::string::npos, "valid HTML5 doctype");
        ctx.expect(html.find("<svg ") != std::string::npos, "contains inline SVG");
        ctx.expect(html.find("http://") == std::string::npos &&
                       html.find("https://") == std::string::npos,
                   "zero external HTTP/HTTPS URLs");
        ctx.expect(html.find("<script>alert") == std::string::npos,
                   "raw <script> payload strictly escaped");
        ctx.expect(html.find("&lt;script&gt;alert(&quot;xss&quot;)&lt;/script&gt;") !=
                       std::string::npos,
                   "HTML-escaped XSS payload present");
        ctx.expect(html.find("pkg&amp;Co") != std::string::npos, "ampersand escaped");
        ctx.expect(html.find("app&#39;s") != std::string::npos, "single quote escaped");

        const std::string json_text = argo::build::render_timings_json(events, meta);
        const auto parsed = argo::json::parse_json(json_text);
        ctx.expect(parsed.has_value(), "rendered timings JSON parses cleanly");
        if (parsed) {
            const auto* sv = parsed->find("schema_version");
            ctx.expect(sv != nullptr && sv->as_int() != nullptr && *sv->as_int() == 1,
                       "schema_version == 1");
            const auto* cp_arr = parsed->find("critical_path");
            ctx.expect(cp_arr != nullptr && cp_arr->is_array() && cp_arr->as_array()->size() == 2,
                       "JSON critical_path contains 2 entries");
            const auto* units = parsed->find("units");
            ctx.expect(units != nullptr && units->is_array() && units->as_array()->size() == 2,
                       "JSON units contains 2 entries");
        }

        auto tmp = argo::test::TempDir::create("timings-artifacts");
        ctx.expect(tmp.has_value(), "created temp dir for artifacts");
        if (tmp) {
            const auto out_dir = tmp->path() / "argo-timings";
            const auto written = argo::build::write_timings_artifacts(out_dir, events, meta);
            ctx.expect(written.has_value(), "write_timings_artifacts succeeded");
            if (written) {
                const auto h = argo::fs::read_text_file(written->html_path);
                const auto j = argo::fs::read_text_file(written->json_path);
                ctx.expect(h.has_value() && *h == html, "argo-timing.html matches rendered HTML");
                ctx.expect(j.has_value() && *j == json_text,
                           "argo-timing.json matches rendered JSON");
            }
        }
    }

    return ctx.summary();
}
