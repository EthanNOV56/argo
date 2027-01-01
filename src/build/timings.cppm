export module argo.build.timings;

import std;
import argo.fs;
import argo.json;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.build.timings`)
// Build timing collector, O(V+E) DAG critical-path DP, O(N log N) sweep-line
// concurrency curve, O(N log L) Gantt lane packing, and single-file self-
// contained HTML/SVG + JSON timing report emitters.
// ---------------------------------------------------------------------------

export namespace argo::build {

struct TimingEvent {
    std::string id;
    std::string label;
    std::string package = {};
    std::string phase = "compile";
    double start_ms = 0.0;
    double end_ms = 0.0;
    bool cache_hit = false;
    std::vector<std::string> deps = {};
    std::size_t worker = 0;

    [[nodiscard]] double duration_ms() const noexcept {
        return (end_ms > start_ms) ? (end_ms - start_ms) : 0.0;
    }
};

struct TimingMetadata {
    std::string profile = "debug";
    std::string toolchain = "clang";
    std::size_t jobs = 1;
    std::string generated_at = {};
    std::size_t cas_hits = 0;
    std::size_t cas_misses = 0;
};

// Thread-safe timing event recorder for parallel DAG builds.
class TimingSink {
  public:
    TimingSink() noexcept;

    void record(TimingEvent event);
    [[nodiscard]] double elapsed_ms_since_origin() const noexcept;
    [[nodiscard]] std::vector<TimingEvent> snapshot() const;
    void clear();

  private:
    std::chrono::steady_clock::time_point origin_;
    mutable std::mutex mtx_;
    std::vector<TimingEvent> events_;
};

struct CriticalPathResult {
    double total_wall_ms = 0.0;
    double critical_path_ms = 0.0;
    double total_cpu_ms = 0.0;
    double concurrency_efficiency = 0.0;
    std::vector<std::string> path_ids = {};
    std::set<std::string, std::less<>> path_set = {};
};

struct ConcurrencyPoint {
    double time_ms = 0.0;
    std::size_t active = 0;
};

struct PackedLane {
    std::size_t event_index = 0;
    std::size_t lane = 0;
};

struct TimingArtifacts {
    std::filesystem::path html_path;
    std::filesystem::path json_path;
};

// HTML-escapes `&`, `<`, `>`, `"`, `'` unconditionally.
[[nodiscard]] std::string html_escape(std::string_view text);

// Computes the exact DAG critical path in O(V + E) time.
[[nodiscard]] CriticalPathResult compute_critical_path(std::span<const TimingEvent> events);

// Computes the canonical sweep-line concurrency curve in O(N log N) time.
[[nodiscard]] std::vector<ConcurrencyPoint>
compute_concurrency_curve(std::span<const TimingEvent> events);

// Packs Gantt bars greedily into the minimum number of non-overlapping lanes
// in O(N log L) time. Returns `(assignments, total_lane_count)`.
[[nodiscard]] std::pair<std::vector<PackedLane>, std::size_t>
pack_gantt_lanes(std::span<const TimingEvent> events);

// Renders a single-file, zero-external-dependency HTML5 + inline SVG Gantt chart.
[[nodiscard]] std::string render_timings_html(std::span<const TimingEvent> events,
                                              const TimingMetadata& meta);

// Renders the structured `argo-timing.json` schema.
[[nodiscard]] std::string render_timings_json(std::span<const TimingEvent> events,
                                              const TimingMetadata& meta);

// Atomically writes `argo-timing.html` and `argo-timing.json` under `out_dir`.
[[nodiscard]] std::expected<TimingArtifacts, std::string>
write_timings_artifacts(const std::filesystem::path& out_dir, std::span<const TimingEvent> events,
                        const TimingMetadata& meta);

} // namespace argo::build

// ---------------------------------------------------------------------------
// Implementations
// ---------------------------------------------------------------------------

namespace argo::build {

namespace {

[[nodiscard]] double round3(double v) noexcept {
    return std::round(v * 1000.0) / 1000.0;
}

[[nodiscard]] std::string current_utc_timestamp() {
    const auto now = std::chrono::system_clock::now();
    const auto secs = std::chrono::floor<std::chrono::seconds>(now);
    return std::format("{:%Y-%m-%dT%H:%M:%SZ}", secs);
}

[[nodiscard]] std::vector<TimingEvent> sorted_events_copy(std::span<const TimingEvent> events) {
    std::vector<TimingEvent> out(events.begin(), events.end());
    std::ranges::sort(out, [](const TimingEvent& a, const TimingEvent& b) {
        if (a.start_ms != b.start_ms) {
            return a.start_ms < b.start_ms;
        }
        return a.id < b.id;
    });
    return out;
}

} // namespace

TimingSink::TimingSink() noexcept : origin_(std::chrono::steady_clock::now()) {}

void TimingSink::record(TimingEvent event) {
    std::scoped_lock lock(mtx_);
    events_.push_back(std::move(event));
}

double TimingSink::elapsed_ms_since_origin() const noexcept {
    const auto now = std::chrono::steady_clock::now();
    const auto dur = std::chrono::duration<double, std::milli>(now - origin_);
    return std::max(0.0, dur.count());
}

std::vector<TimingEvent> TimingSink::snapshot() const {
    std::scoped_lock lock(mtx_);
    return events_;
}

void TimingSink::clear() {
    std::scoped_lock lock(mtx_);
    events_.clear();
}

std::string html_escape(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (const char c : text) {
        switch (c) {
        case '&':
            out += "&amp;";
            break;
        case '<':
            out += "&lt;";
            break;
        case '>':
            out += "&gt;";
            break;
        case '"':
            out += "&quot;";
            break;
        case '\'':
            out += "&#39;";
            break;
        default:
            out.push_back(c);
            break;
        }
    }
    return out;
}

CriticalPathResult compute_critical_path(std::span<const TimingEvent> events) {
    CriticalPathResult result;
    const std::size_t n = events.size();
    if (n == 0) {
        return result;
    }

    std::map<std::string_view, std::size_t> id_to_idx;
    double min_start = events[0].start_ms;
    double max_end = events[0].end_ms;
    for (std::size_t i = 0; i < n; ++i) {
        id_to_idx.try_emplace(events[i].id, i);
        min_start = std::min(min_start, events[i].start_ms);
        max_end = std::max(max_end, events[i].end_ms);
        result.total_cpu_ms += events[i].duration_ms();
    }
    result.total_wall_ms = std::max(0.0, max_end - std::min(0.0, min_start));
    if (result.total_wall_ms == 0.0 && max_end > min_start) {
        result.total_wall_ms = max_end - min_start;
    }

    // Build adjacency list (u -> v where u is a dep of v) and indegrees.
    std::vector<std::vector<std::size_t>> adj(n);
    std::vector<std::vector<std::size_t>> preds(n);
    std::vector<std::size_t> indeg(n, 0);

    for (std::size_t v = 0; v < n; ++v) {
        std::set<std::size_t> seen_deps;
        for (const auto& dep_id : events[v].deps) {
            const auto it = id_to_idx.find(dep_id);
            if (it == id_to_idx.end() || it->second == v) {
                continue;
            }
            const std::size_t u = it->second;
            if (seen_deps.insert(u).second) {
                adj[u].push_back(v);
                preds[v].push_back(u);
                ++indeg[v];
            }
        }
    }

    // Kahn's topological sort with deterministic index ordering.
    std::priority_queue<std::size_t, std::vector<std::size_t>, std::greater<>> ready;
    for (std::size_t i = 0; i < n; ++i) {
        if (indeg[i] == 0) {
            ready.push(i);
        }
    }

    std::vector<std::size_t> topo;
    topo.reserve(n);
    std::vector<bool> visited(n, false);
    while (!ready.empty()) {
        const std::size_t u = ready.top();
        ready.pop();
        visited[u] = true;
        topo.push_back(u);
        for (const std::size_t v : adj[u]) {
            if (--indeg[v] == 0) {
                ready.push(v);
            }
        }
    }
    // Append any nodes left over if caller supplied a cyclic graph.
    for (std::size_t i = 0; i < n; ++i) {
        if (!visited[i]) {
            topo.push_back(i);
        }
    }

    constexpr std::size_t kNone = std::numeric_limits<std::size_t>::max();
    std::vector<double> longest(n, 0.0);
    std::vector<std::size_t> best_pred(n, kNone);
    for (std::size_t i = 0; i < n; ++i) {
        longest[i] = events[i].duration_ms();
    }

    for (const std::size_t v : topo) {
        const double dv = events[v].duration_ms();
        for (const std::size_t u : preds[v]) {
            const double cand = longest[u] + dv;
            if (cand > longest[v] || (cand == longest[v] && best_pred[v] != kNone &&
                                      events[u].id < events[best_pred[v]].id)) {
                longest[v] = cand;
                best_pred[v] = u;
            }
        }
    }

    std::size_t best_end = 0;
    for (std::size_t i = 1; i < n; ++i) {
        if (longest[i] > longest[best_end] ||
            (longest[i] == longest[best_end] && events[i].id < events[best_end].id)) {
            best_end = i;
        }
    }

    result.critical_path_ms = longest[best_end];
    if (result.total_wall_ms > 0.0) {
        result.concurrency_efficiency = result.total_cpu_ms / result.total_wall_ms;
    }

    std::vector<bool> on_chain(n, false);
    std::size_t cur = best_end;
    while (cur != kNone && !on_chain[cur]) {
        on_chain[cur] = true;
        result.path_ids.push_back(events[cur].id);
        cur = best_pred[cur];
    }
    std::ranges::reverse(result.path_ids);
    for (const auto& id : result.path_ids) {
        result.path_set.insert(id);
    }

    return result;
}

std::vector<ConcurrencyPoint> compute_concurrency_curve(std::span<const TimingEvent> events) {
    struct Delta {
        double time_ms = 0.0;
        int delta = 0;
    };

    std::vector<Delta> sweep;
    sweep.reserve(events.size() * 2);
    for (const auto& ev : events) {
        if (ev.duration_ms() <= 0.0) {
            continue;
        }
        sweep.push_back(Delta{ev.start_ms, +1});
        sweep.push_back(Delta{ev.end_ms, -1});
    }

    // Sort by time ascending, with `-1` before `+1` at identical timestamps.
    std::ranges::sort(sweep, [](const Delta& a, const Delta& b) {
        if (a.time_ms != b.time_ms) {
            return a.time_ms < b.time_ms;
        }
        return a.delta < b.delta;
    });

    std::vector<ConcurrencyPoint> curve;
    curve.reserve(sweep.size());
    std::int64_t active = 0;
    for (std::size_t i = 0; i < sweep.size();) {
        const double t = sweep[i].time_ms;
        while (i < sweep.size() && sweep[i].time_ms == t) {
            active += sweep[i].delta;
            ++i;
        }
        const std::size_t clamped = (active > 0) ? static_cast<std::size_t>(active) : 0;
        curve.push_back(ConcurrencyPoint{t, clamped});
    }
    return curve;
}

std::pair<std::vector<PackedLane>, std::size_t>
pack_gantt_lanes(std::span<const TimingEvent> events) {
    const std::size_t n = events.size();
    std::vector<std::size_t> order(n);
    std::iota(order.begin(), order.end(), 0);
    std::ranges::sort(order, [&](std::size_t a, std::size_t b) {
        if (events[a].start_ms != events[b].start_ms) {
            return events[a].start_ms < events[b].start_ms;
        }
        const double da = events[a].duration_ms();
        const double db = events[b].duration_ms();
        if (da != db) {
            return da > db;
        }
        return events[a].id < events[b].id;
    });

    using LaneEntry = std::pair<double, std::size_t>; // (end_ms, lane_idx)
    std::priority_queue<LaneEntry, std::vector<LaneEntry>, std::greater<>> lanes;
    std::size_t next_lane = 0;

    std::vector<PackedLane> packed;
    packed.reserve(n);
    for (const std::size_t idx : order) {
        const auto& ev = events[idx];
        std::size_t lane = 0;
        if (!lanes.empty() && lanes.top().first <= ev.start_ms) {
            lane = lanes.top().second;
            lanes.pop();
        } else {
            lane = next_lane++;
        }
        lanes.emplace(std::max(ev.start_ms, ev.end_ms), lane);
        packed.push_back(PackedLane{idx, lane});
    }
    return {std::move(packed), next_lane};
}

std::string render_timings_json(std::span<const TimingEvent> events, const TimingMetadata& meta) {
    const auto sorted = sorted_events_copy(events);
    const auto cp = compute_critical_path(sorted);
    const auto curve = compute_concurrency_curve(sorted);

    argo::json::JsonValue::Object root;
    root.emplace("schema_version", argo::json::JsonValue{1});
    root.emplace("generated_at",
                 argo::json::JsonValue{meta.generated_at.empty() ? current_utc_timestamp()
                                                                 : meta.generated_at});
    root.emplace("profile", argo::json::JsonValue{meta.profile});
    root.emplace("toolchain", argo::json::JsonValue{meta.toolchain});
    root.emplace("jobs", argo::json::JsonValue{static_cast<std::int64_t>(meta.jobs)});
    root.emplace("total_ms", argo::json::JsonValue{round3(cp.total_wall_ms)});
    root.emplace("critical_path_ms", argo::json::JsonValue{round3(cp.critical_path_ms)});
    root.emplace("cas_hits", argo::json::JsonValue{static_cast<std::int64_t>(meta.cas_hits)});
    root.emplace("cas_misses", argo::json::JsonValue{static_cast<std::int64_t>(meta.cas_misses)});

    argo::json::JsonValue::Array cp_arr;
    cp_arr.reserve(cp.path_ids.size());
    for (const auto& id : cp.path_ids) {
        cp_arr.emplace_back(id);
    }
    root.emplace("critical_path", argo::json::JsonValue{std::move(cp_arr)});

    argo::json::JsonValue::Array units_arr;
    units_arr.reserve(sorted.size());
    for (const auto& ev : sorted) {
        argo::json::JsonValue::Object u;
        u.emplace("id", argo::json::JsonValue{ev.id});
        u.emplace("package", argo::json::JsonValue{ev.package});
        u.emplace("phase", argo::json::JsonValue{ev.phase});
        u.emplace("label", argo::json::JsonValue{ev.label});
        u.emplace("worker", argo::json::JsonValue{static_cast<std::int64_t>(ev.worker)});
        u.emplace("start_ms", argo::json::JsonValue{round3(ev.start_ms)});
        u.emplace("end_ms", argo::json::JsonValue{round3(ev.end_ms)});
        u.emplace("duration_ms", argo::json::JsonValue{round3(ev.duration_ms())});
        u.emplace("cached", argo::json::JsonValue{ev.cache_hit});
        u.emplace("critical", argo::json::JsonValue{cp.path_set.contains(ev.id)});

        argo::json::JsonValue::Array deps_arr;
        deps_arr.reserve(ev.deps.size());
        for (const auto& d : ev.deps) {
            deps_arr.emplace_back(d);
        }
        u.emplace("deps", argo::json::JsonValue{std::move(deps_arr)});
        units_arr.emplace_back(std::move(u));
    }
    root.emplace("units", argo::json::JsonValue{std::move(units_arr)});

    argo::json::JsonValue::Array curve_arr;
    curve_arr.reserve(curve.size());
    for (const auto& pt : curve) {
        argo::json::JsonValue::Object c;
        c.emplace("time_ms", argo::json::JsonValue{round3(pt.time_ms)});
        c.emplace("active", argo::json::JsonValue{static_cast<std::int64_t>(pt.active)});
        curve_arr.emplace_back(std::move(c));
    }
    root.emplace("concurrency", argo::json::JsonValue{std::move(curve_arr)});

    return argo::json::serialize_json(argo::json::JsonValue{std::move(root)}, /*pretty=*/true) +
           "\n";
}

std::string render_timings_html(std::span<const TimingEvent> events, const TimingMetadata& meta) {
    const auto sorted = sorted_events_copy(events);
    const auto cp = compute_critical_path(sorted);
    const auto curve = compute_concurrency_curve(sorted);
    const auto [packed, lane_count] = pack_gantt_lanes(sorted);

    const std::string ts = meta.generated_at.empty() ? current_utc_timestamp() : meta.generated_at;
    const double span_ms = std::max(cp.total_wall_ms, 0.001);

    constexpr double kSvgW = 1100.0;
    constexpr double kPadL = 16.0;
    constexpr double kPadR = 16.0;
    constexpr double kPlotW = kSvgW - kPadL - kPadR;
    constexpr double kRowH = 22.0;
    constexpr double kRowGap = 4.0;
    constexpr double kTopAxis = 28.0;

    const std::size_t safe_lanes = std::max<std::size_t>(lane_count, 1);
    const double gantt_h = kTopAxis + static_cast<double>(safe_lanes) * (kRowH + kRowGap) + 16.0;

    std::size_t cached_count = 0;
    for (const auto& ev : sorted) {
        if (ev.cache_hit) {
            ++cached_count;
        }
    }

    std::string html;
    html.reserve(8192 + sorted.size() * 256);

    html += "<!DOCTYPE html>\n<html lang=\"en\">\n<head>\n<meta charset=\"utf-8\">\n";
    html += "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">\n";
    html += "<title>Argo Build Timings</title>\n<style>\n";
    html += ":root{color-scheme:light dark;--bg:#ffffff;--fg:#1f2328;--muted:#57606a;"
            "--card:#f6f8fa;--border:#d0d7de;--bar:#2b6cb0;--crit:#d9480f;--hit:#2f9e44;"
            "--axis:#8c959f;}\n"
            "@media (prefers-color-scheme:dark){:root{--bg:#0d1117;--fg:#e6edf3;--muted:#8b949e;"
            "--card:#161b22;--border:#30363d;--bar:#58a6ff;--crit:#ff7b72;--hit:#3fb950;"
            "--axis:#6e7681;}}\n"
            "body{font-family:system-ui,-apple-system,sans-serif;background:var(--bg);"
            "color:var(--fg);margin:24px auto;max-width:1160px;padding:0 16px;}\n"
            "h1,h2{margin:0 0 12px 0;font-weight:600;}\n"
            ".meta{display:grid;grid-template-columns:repeat(auto-fit,minmax(160px,1fr));"
            "gap:10px;margin:16px 0 24px 0;}\n"
            ".card{background:var(--card);border:1px solid var(--border);border-radius:8px;"
            "padding:10px 12px;}\n"
            ".card .k{font-size:12px;color:var(--muted);}\n"
            ".card .v{font-size:18px;font-weight:600;margin-top:2px;}\n"
            ".panel{background:var(--card);border:1px solid var(--border);border-radius:8px;"
            "padding:12px;margin-bottom:20px;overflow-x:auto;}\n"
            ".legend{display:flex;gap:16px;font-size:12px;color:var(--muted);margin-bottom:8px;}\n"
            ".swatch{display:inline-block;width:12px;height:12px;border-radius:2px;"
            "vertical-align:-2px;margin-right:4px;}\n"
            ".bar-normal{fill:var(--bar);}\n"
            ".bar-critical{fill:var(--crit);}\n"
            ".bar-cached{fill:var(--hit);}\n"
            ".bar-label{fill:#ffffff;font-size:11px;font-family:ui-monospace,monospace;"
            "pointer-events:none;}\n"
            ".axis-text{fill:var(--muted);font-size:11px;font-family:ui-monospace,monospace;}\n"
            ".axis-line{stroke:var(--border);stroke-width:1;}\n"
            "table{width:100%;border-collapse:collapse;font-size:13px;}\n"
            "th,td{text-align:left;padding:6px 10px;border-bottom:1px solid var(--border);}\n"
            "th{color:var(--muted);font-weight:600;}\n"
            ".num{text-align:right;font-family:ui-monospace,monospace;}\n"
            ".badge-crit{color:var(--crit);font-weight:600;}\n"
            ".badge-hit{color:var(--hit);font-weight:600;}\n";
    html += "</style>\n</head>\n<body>\n";

    html += "<h1>Argo Build Timings</h1>\n";
    html += std::format("<div style=\"color:var(--muted);font-size:13px;\">Generated {} &middot; "
                        "profile: <strong>{}</strong> &middot; toolchain: <strong>{}</strong> "
                        "&middot; jobs: <strong>{}</strong></div>\n",
                        html_escape(ts), html_escape(meta.profile), html_escape(meta.toolchain),
                        meta.jobs);

    html += "<div class=\"meta\">\n";
    html += std::format("<div class=\"card\"><div class=\"k\">Wall Time</div>"
                        "<div class=\"v\">{:.1f} ms</div></div>\n",
                        cp.total_wall_ms);
    html += std::format("<div class=\"card\"><div class=\"k\">Critical Path</div>"
                        "<div class=\"v\">{:.1f} ms</div></div>\n",
                        cp.critical_path_ms);
    html += std::format("<div class=\"card\"><div class=\"k\">Avg Concurrency</div>"
                        "<div class=\"v\">{:.2f}x</div></div>\n",
                        cp.concurrency_efficiency);
    html += std::format("<div class=\"card\"><div class=\"k\">Units</div>"
                        "<div class=\"v\">{} ({} cached)</div></div>\n",
                        sorted.size(), cached_count);
    if (meta.cas_hits > 0 || meta.cas_misses > 0) {
        const std::size_t total_cas = meta.cas_hits + meta.cas_misses;
        const double pct =
            (total_cas > 0)
                ? (100.0 * static_cast<double>(meta.cas_hits) / static_cast<double>(total_cas))
                : 0.0;
        html += std::format("<div class=\"card\"><div class=\"k\">CAS Hit Rate</div>"
                            "<div class=\"v\">{:.1f}% ({}/{})</div></div>\n",
                            pct, meta.cas_hits, total_cas);
    }
    html += "</div>\n";

    // Inline SVG Gantt Timeline
    html += "<div class=\"panel\">\n<h2>Gantt Timeline</h2>\n";
    html += "<div class=\"legend\">"
            "<span><i class=\"swatch\" style=\"background:var(--crit)\"></i>Critical Path</span>"
            "<span><i class=\"swatch\" style=\"background:var(--bar)\"></i>Compiled</span>"
            "<span><i class=\"swatch\" style=\"background:var(--hit)\"></i>Cache Hit</span>"
            "</div>\n";
    html += std::format("<svg viewBox=\"0 0 {:.0f} {:.0f}\" width=\"100%\" role=\"img\" "
                        "aria-label=\"Build Gantt Timeline\">\n",
                        kSvgW, gantt_h);

    // Grid lines & millisecond ticks (5 intervals)
    for (int tick = 0; tick <= 5; ++tick) {
        const double frac = static_cast<double>(tick) / 5.0;
        const double x = kPadL + frac * kPlotW;
        const double t_ms = frac * cp.total_wall_ms;
        html += std::format("<line class=\"axis-line\" x1=\"{:.1f}\" y1=\"{:.1f}\" "
                            "x2=\"{:.1f}\" y2=\"{:.1f}\"/>\n",
                            x, kTopAxis - 6.0, x, gantt_h - 8.0);
        html += std::format("<text class=\"axis-text\" x=\"{:.1f}\" y=\"16\" "
                            "text-anchor=\"{}\">{:.0f} ms</text>\n",
                            x, (tick == 5 ? "end" : (tick == 0 ? "start" : "middle")), t_ms);
    }

    for (const auto& entry : packed) {
        const auto& ev = sorted[entry.event_index];
        const bool is_crit = cp.path_set.contains(ev.id);
        const std::string_view cls =
            is_crit ? "bar-critical" : (ev.cache_hit ? "bar-cached" : "bar-normal");
        const double x = kPadL + (std::max(0.0, ev.start_ms) / span_ms) * kPlotW;
        const double raw_w = (ev.duration_ms() / span_ms) * kPlotW;
        const double w = std::max(2.0, std::min(raw_w, kPadL + kPlotW - x));
        const double y = kTopAxis + static_cast<double>(entry.lane) * (kRowH + kRowGap);

        const std::string escaped_label = html_escape(ev.label.empty() ? ev.id : ev.label);
        const std::string tooltip = html_escape(std::format(
            "{} [{} / {}] {:.1f} ms ({:.1f}..{:.1f} ms){}{}", ev.label.empty() ? ev.id : ev.label,
            ev.package, ev.phase, ev.duration_ms(), ev.start_ms, ev.end_ms,
            ev.cache_hit ? " [cached]" : "", is_crit ? " [critical]" : ""));

        html += std::format("<g><rect class=\"{}\" x=\"{:.2f}\" y=\"{:.2f}\" width=\"{:.2f}\" "
                            "height=\"{:.1f}\" rx=\"3\"/>",
                            cls, x, y, w, kRowH);
        if (w >= 48.0) {
            html += std::format("<text class=\"bar-label\" x=\"{:.2f}\" y=\"{:.2f}\">{}</text>",
                                x + 5.0, y + 15.0, escaped_label);
        }
        html += std::format("<title>{}</title></g>\n", tooltip);
    }
    html += "</svg>\n</div>\n";

    // Inline SVG Concurrency Chart
    constexpr double kConcH = 120.0;
    constexpr double kConcTop = 14.0;
    constexpr double kConcBottom = 22.0;
    constexpr double kConcPlotH = kConcH - kConcTop - kConcBottom;
    std::size_t peak_active = 1;
    for (const auto& pt : curve) {
        peak_active = std::max(peak_active, pt.active);
    }

    html += "<div class=\"panel\">\n<h2>Concurrency Utilization</h2>\n";
    html += std::format("<svg viewBox=\"0 0 {:.0f} {:.0f}\" width=\"100%\" role=\"img\" "
                        "aria-label=\"Concurrency Utilization\">\n",
                        kSvgW, kConcH);
    html += std::format("<line class=\"axis-line\" x1=\"{:.1f}\" y1=\"{:.1f}\" "
                        "x2=\"{:.1f}\" y2=\"{:.1f}\"/>\n",
                        kPadL, kConcTop + kConcPlotH, kPadL + kPlotW, kConcTop + kConcPlotH);
    html += std::format("<text class=\"axis-text\" x=\"{:.1f}\" y=\"12\">peak: {} active</text>\n",
                        kPadL, peak_active);

    if (!curve.empty()) {
        std::string pts;
        const double base_y = kConcTop + kConcPlotH;
        pts += std::format("{:.2f},{:.2f} ", kPadL, base_y);
        double prev_y = base_y;
        for (const auto& pt : curve) {
            const double x = kPadL + (std::max(0.0, pt.time_ms) / span_ms) * kPlotW;
            const double y =
                base_y -
                (static_cast<double>(pt.active) / static_cast<double>(peak_active)) * kConcPlotH;
            pts += std::format("{:.2f},{:.2f} {:.2f},{:.2f} ", x, prev_y, x, y);
            prev_y = y;
        }
        pts += std::format("{:.2f},{:.2f}", kPadL + kPlotW, base_y);
        html += std::format("<polygon points=\"{}\" fill=\"var(--bar)\" fill-opacity=\"0.25\"/>\n",
                            pts);
        html += std::format("<polyline points=\"{}\" fill=\"none\" stroke=\"var(--bar)\" "
                            "stroke-width=\"1.5\"/>\n",
                            pts);
    }
    html += "</svg>\n</div>\n";

    // Slowest units table
    std::vector<std::size_t> by_dur(sorted.size());
    std::iota(by_dur.begin(), by_dur.end(), 0);
    std::ranges::sort(by_dur, [&](std::size_t a, std::size_t b) {
        if (sorted[a].duration_ms() != sorted[b].duration_ms()) {
            return sorted[a].duration_ms() > sorted[b].duration_ms();
        }
        return sorted[a].id < sorted[b].id;
    });

    html += "<div class=\"panel\">\n<h2>Units by Duration</h2>\n<table>\n"
            "<thead><tr><th>Unit</th><th>Package</th><th>Phase</th>"
            "<th class=\"num\">Start (ms)</th><th class=\"num\">Duration (ms)</th>"
            "<th>Status</th></tr></thead>\n<tbody>\n";
    for (const std::size_t idx : by_dur) {
        const auto& ev = sorted[idx];
        const bool is_crit = cp.path_set.contains(ev.id);
        std::string status = "ok";
        if (is_crit && ev.cache_hit) {
            status = "<span class=\"badge-crit\">critical</span> / "
                     "<span class=\"badge-hit\">cached</span>";
        } else if (is_crit) {
            status = "<span class=\"badge-crit\">critical</span>";
        } else if (ev.cache_hit) {
            status = "<span class=\"badge-hit\">cached</span>";
        }
        html += std::format(
            "<tr><td>{}</td><td>{}</td><td>{}</td>"
            "<td class=\"num\">{:.1f}</td><td class=\"num\">{:.1f}</td><td>{}</td></tr>\n",
            html_escape(ev.label.empty() ? ev.id : ev.label), html_escape(ev.package),
            html_escape(ev.phase), ev.start_ms, ev.duration_ms(), status);
    }
    html += "</tbody>\n</table>\n</div>\n</body>\n</html>\n";
    return html;
}

std::expected<TimingArtifacts, std::string>
write_timings_artifacts(const std::filesystem::path& out_dir, std::span<const TimingEvent> events,
                        const TimingMetadata& meta) {
    if (auto mk = argo::fs::create_directories(out_dir); !mk) {
        return std::unexpected(std::move(mk.error()));
    }

    const auto html_path = out_dir / "argo-timing.html";
    const auto json_path = out_dir / "argo-timing.json";

    const std::string html = render_timings_html(events, meta);
    if (auto w = argo::fs::write_text_file_atomic(html_path, html); !w) {
        return std::unexpected(std::move(w.error()));
    }

    const std::string json = render_timings_json(events, meta);
    if (auto w = argo::fs::write_text_file_atomic(json_path, json); !w) {
        return std::unexpected(std::move(w.error()));
    }

    return TimingArtifacts{html_path, json_path};
}

} // namespace argo::build
