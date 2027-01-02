export module argo.build.bloat;

import std;
import argo.fs;
import argo.json;
import argo.process;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.build.bloat`)
// Binary section breakdown and text-symbol bloat analyzer backed by
// `llvm-size`/`size` and `llvm-nm`/`nm`, with optional namespace aggregation,
// snapshot delta tracking, and symbol-size budgets.
// ---------------------------------------------------------------------------

export namespace argo::build {

struct SectionSizes {
    std::uint64_t text = 0;
    std::uint64_t rodata = 0;
    std::uint64_t data = 0;
    std::uint64_t bss = 0;
};

struct SymbolEntry {
    std::string name = {};
    std::string group = {};
    std::uint64_t size = 0;
    double pct_text = 0.0;
};

struct BloatOptions {
    std::size_t top_n = 20;
    std::string group_by = "symbol"; /* "symbol" | "namespace" */
    std::optional<std::uint64_t> warn_symbol_size = std::nullopt;
    std::optional<std::uint64_t> max_symbol_size = std::nullopt;
    std::string format = "text"; /* "text" | "json" */
};

struct BloatReport {
    std::filesystem::path binary = {};
    SectionSizes sections = {};
    std::optional<SectionSizes> previous_sections = std::nullopt;
    std::vector<SymbolEntry> top_symbols = {};
    std::size_t warn_exceeded_count = 0;
    std::size_t max_exceeded_count = 0;
    std::size_t total_text_symbols = 0;
    std::vector<std::string> notes = {};
};

// Parses a byte size specification with case-insensitive IEC suffixes:
// none / `B`, `K` / `KiB` (*1024), `M` / `MiB` (*1024^2), `G` / `GiB` (*1024^3).
// Rejects empty, negative, overflow, and invalid inputs.
[[nodiscard]] std::expected<std::uint64_t, std::string> parse_byte_size(std::string_view spec);

// Formats a byte count concisely (e.g. `"328.0 KiB"`, `"4.3 KiB"`, `"512 B"`).
[[nodiscard]] std::string format_byte_size_short(std::uint64_t bytes);

// Extracts the top-level namespace / class prefix from a demangled C++ symbol
// (e.g. `"mylib::Engine"`, `"std"`, or `"(global)"`), stripping return types,
// parameter lists, template arguments, ABI tags, and C++23 module suffixes.
[[nodiscard]] std::string extract_symbol_namespace(std::string_view demangled);

// Parses `llvm-size -A` / `size -A` SysV section listing output, summing
// `.text`/`__text`, `.rodata`/`.rdata`/`__const`, `.data`/`__data`, and `.bss`/`__bss`.
[[nodiscard]] SectionSizes parse_size_sysv_output(std::string_view stdout_text);

// Parses `llvm-nm --demangle --size-sort --radix=d --print-size` or
// `nm -C --size-sort --radix=d --print-size` lines `<addr> <size_dec> <type> <name>`,
// keeping code symbols (`T`/`t`/`W`/`w`) with `size > 0`, sorted descending by size.
[[nodiscard]] std::vector<SymbolEntry> parse_nm_text_symbols(std::string_view stdout_text);

// Probes `llvm-size`/`size` and `llvm-nm`/`nm`, analyzes `binary_path`, computes
// optional section deltas against `snapshot_path` (updating the snapshot on disk),
// counts symbol-size budget violations across all text symbols before slicing,
// and optionally aggregates by namespace.
[[nodiscard]] std::expected<BloatReport, std::string>
analyze_binary_bloat(const std::filesystem::path& binary_path, const BloatOptions& opts,
                     argo::process::ProcessRunner& runner,
                     const std::optional<std::filesystem::path>& snapshot_path = std::nullopt);

// Formats a bloat report as a human-readable terminal table.
[[nodiscard]] std::string format_bloat_text(const BloatReport& report, const BloatOptions& opts);

// Formats a bloat report as deterministic pretty-printed JSON.
[[nodiscard]] std::string format_bloat_json(const BloatReport& report, const BloatOptions& opts);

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

[[nodiscard]] std::string to_lower_ascii(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (const char c : s) {
        if (c >= 'A' && c <= 'Z') {
            out.push_back(static_cast<char>(c - 'A' + 'a'));
        } else {
            out.push_back(c);
        }
    }
    return out;
}

[[nodiscard]] std::int64_t clamp_u64_to_i64(std::uint64_t v) noexcept {
    constexpr auto kMax = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
    return (v > kMax) ? std::numeric_limits<std::int64_t>::max() : static_cast<std::int64_t>(v);
}

[[nodiscard]] std::int64_t signed_byte_delta(std::uint64_t curr, std::uint64_t prev) noexcept {
    constexpr auto kMax = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
    if (curr >= prev) {
        const std::uint64_t diff = curr - prev;
        return (diff > kMax) ? std::numeric_limits<std::int64_t>::max()
                             : static_cast<std::int64_t>(diff);
    }
    const std::uint64_t diff = prev - curr;
    return (diff > kMax) ? std::numeric_limits<std::int64_t>::min()
                         : -static_cast<std::int64_t>(diff);
}

[[nodiscard]] std::string format_signed_byte_delta(std::uint64_t curr, std::uint64_t prev) {
    if (curr >= prev) {
        return "+" + format_byte_size_short(curr - prev);
    }
    return "-" + format_byte_size_short(prev - curr);
}

[[nodiscard]] std::uint64_t total_section_bytes(const SectionSizes& s) noexcept {
    return s.text + s.rodata + s.data + s.bss;
}

[[nodiscard]] bool is_operator_punct(char c) noexcept {
    switch (c) {
    case '(':
    case ')':
    case '[':
    case ']':
    case '<':
    case '>':
    case '=':
    case '!':
    case '+':
    case '-':
    case '*':
    case '/':
    case '%':
    case '^':
    case '&':
    case '|':
    case '~':
    case ',':
        return true;
    default:
        return false;
    }
}

[[nodiscard]] bool is_ident_char(char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

[[nodiscard]] bool starts_with_word(std::string_view s, std::size_t pos,
                                    std::string_view word) noexcept {
    if (pos + word.size() > s.size()) {
        return false;
    }
    if (s.substr(pos, word.size()) != word) {
        return false;
    }
    if (pos > 0 && is_ident_char(s[pos - 1])) {
        return false;
    }
    return true;
}

[[nodiscard]] std::size_t skip_operator_token(std::string_view s, std::size_t pos) noexcept {
    // Assumes `s.substr(pos)` starts with `"operator"`.
    std::size_t cur = pos + std::string_view("operator").size();
    if (cur >= s.size()) {
        return cur;
    }
    if (s.substr(cur, 2) == "()") {
        return cur + 2;
    }
    if (s.substr(cur, 2) == "[]") {
        return cur + 2;
    }
    if (s.substr(cur, 3) == "<=>" || s.substr(cur, 3) == "<<=" || s.substr(cur, 3) == ">>=" ||
        s.substr(cur, 3) == "->*") {
        return cur + 3;
    }
    if (s.substr(cur, 2) == "->" || s.substr(cur, 2) == "<<" || s.substr(cur, 2) == ">>" ||
        s.substr(cur, 2) == "<=" || s.substr(cur, 2) == ">=" || s.substr(cur, 2) == "==" ||
        s.substr(cur, 2) == "!=" || s.substr(cur, 2) == "+=" || s.substr(cur, 2) == "-=" ||
        s.substr(cur, 2) == "*=" || s.substr(cur, 2) == "/=" || s.substr(cur, 2) == "%=" ||
        s.substr(cur, 2) == "^=" || s.substr(cur, 2) == "&=" || s.substr(cur, 2) == "|=" ||
        s.substr(cur, 2) == "&&" || s.substr(cur, 2) == "||" || s.substr(cur, 2) == "++" ||
        s.substr(cur, 2) == "--") {
        return cur + 2;
    }
    if (is_operator_punct(s[cur])) {
        return cur + 1;
    }
    return cur;
}

[[nodiscard]] std::string clean_namespace_component(std::string_view comp) {
    comp = trim_ascii(comp);
    if (comp.empty()) {
        return {};
    }
    if (comp == "(anonymous namespace)") {
        return std::string(comp);
    }

    // Strip template arguments `<...>`, ABI tags `[...]`, and C++23 module suffixes `@...`.
    const bool is_op = starts_with_word(comp, 0, "operator");
    std::size_t cut = comp.size();
    for (std::size_t i = 0; i < comp.size(); ++i) {
        if (is_op && i == 0) {
            i = skip_operator_token(comp, 0);
            if (i >= comp.size()) {
                break;
            }
        }
        const char c = comp[i];
        if (c == '<' || c == '[' || c == '@') {
            cut = i;
            break;
        }
    }
    return std::string(trim_ascii(comp.substr(0, cut)));
}

[[nodiscard]] std::expected<std::string, std::string>
probe_tool(argo::process::ProcessRunner& runner, std::span<const std::string> candidates,
           std::string_view tool_family) {
    for (const std::string& candidate : candidates) {
        argo::process::CommandSpec probe;
        probe.args = {candidate, "--version"};
        probe.capture_output = true;
        const auto res = runner.run(probe);
        if (res && res->exit_code == 0) {
            return candidate;
        }
    }
    return std::unexpected(
        std::format("no '{}' binary found in PATH; install LLVM binutils or GNU binutils",
                    tool_family));
}

[[nodiscard]] bool looks_like_pe_coff(const std::filesystem::path& binary_path,
                                      std::string_view size_stdout) noexcept {
    const std::string ext = to_lower_ascii(binary_path.extension().string());
    if (ext == ".exe" || ext == ".dll" || ext == ".pyd" || ext == ".sys") {
        return true;
    }
    return size_stdout.contains(".rdata") || size_stdout.contains(".pdata") ||
           size_stdout.contains(".xdata");
}

[[nodiscard]] std::vector<std::string> build_tool_candidates(std::string_view llvm_base,
                                                             std::string_view gnu_base) {
    std::vector<std::string> out;
    auto push_unique = [&](std::string cand) {
        if (std::ranges::find(out, cand) == out.end()) {
            out.push_back(std::move(cand));
        }
    };
#ifdef _WIN32
    push_unique(std::string(llvm_base) + ".exe");
#endif
    push_unique(std::format("{}-22", llvm_base));
    push_unique(std::format("{}-21", llvm_base));
    push_unique(std::format("{}-20", llvm_base));
    push_unique(std::format("{}-19", llvm_base));
    push_unique(std::string(llvm_base));
#ifdef _WIN32
    push_unique(std::string(gnu_base) + ".exe");
#endif
    push_unique(std::string(gnu_base));

#ifdef _WIN32
    const std::string exe_name = std::string(llvm_base) + ".exe";
    constexpr std::array<std::string_view, 9> kWinLlvmDirs = {
        R"(C:\Program Files\LLVM\bin)",
        R"(C:\Program Files\Microsoft Visual Studio\18\Community\VC\Tools\Llvm\x64\bin)",
        R"(C:\Program Files\Microsoft Visual Studio\18\Professional\VC\Tools\Llvm\x64\bin)",
        R"(C:\Program Files\Microsoft Visual Studio\18\Enterprise\VC\Tools\Llvm\x64\bin)",
        R"(C:\Program Files\Microsoft Visual Studio\18\BuildTools\VC\Tools\Llvm\x64\bin)",
        R"(C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Tools\Llvm\x64\bin)",
        R"(C:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Tools\Llvm\x64\bin)",
        R"(C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Tools\Llvm\x64\bin)",
        R"(C:\Program Files\Microsoft Visual Studio\2022\BuildTools\VC\Tools\Llvm\x64\bin)",
    };
    for (const std::string_view dir : kWinLlvmDirs) {
        const auto p = std::filesystem::path(dir) / exe_name;
        if (const auto ex = argo::fs::exists(p); ex && *ex) {
            push_unique(p.string());
        }
    }
#endif
    return out;
}

[[nodiscard]] std::string_view extract_stdout(const argo::process::ProcessResult& res) noexcept {
    if (!res.stdout_output.empty() || !res.stderr_output.empty()) {
        return res.stdout_output;
    }
    return res.output;
}

[[nodiscard]] std::optional<SectionSizes>
load_section_snapshot(const std::filesystem::path& snapshot_path) {
    const auto ex = argo::fs::exists(snapshot_path);
    if (!ex || !*ex) {
        return std::nullopt;
    }
    const auto text = argo::fs::read_text_file(snapshot_path);
    if (!text) {
        return std::nullopt;
    }
    const auto parsed = argo::json::parse_json(*text);
    if (!parsed || !parsed->is_object()) {
        return std::nullopt;
    }

    const argo::json::JsonValue* sec_obj = parsed->find("sections");
    if (sec_obj == nullptr || !sec_obj->is_object()) {
        sec_obj = &(*parsed);
    }

    auto read_u64 = [&](std::string_view key) -> std::optional<std::uint64_t> {
        const auto* v = sec_obj->find(key);
        if (v == nullptr || v->as_int() == nullptr || *v->as_int() < 0) {
            return std::nullopt;
        }
        return static_cast<std::uint64_t>(*v->as_int());
    };

    const auto text_sz = read_u64("text");
    const auto rodata_sz = read_u64("rodata");
    const auto data_sz = read_u64("data");
    const auto bss_sz = read_u64("bss");
    if (!text_sz || !rodata_sz || !data_sz || !bss_sz) {
        return std::nullopt;
    }
    return SectionSizes{*text_sz, *rodata_sz, *data_sz, *bss_sz};
}

[[nodiscard]] std::expected<void, std::string>
save_section_snapshot(const std::filesystem::path& snapshot_path,
                      const std::filesystem::path& binary_path, const SectionSizes& sections) {
    if (const auto parent = snapshot_path.parent_path(); !parent.empty()) {
        if (auto mk = argo::fs::create_directories(parent); !mk) {
            return std::unexpected(std::move(mk.error()));
        }
    }

    argo::json::JsonValue::Object sec_obj;
    sec_obj.emplace("text", argo::json::JsonValue{clamp_u64_to_i64(sections.text)});
    sec_obj.emplace("rodata", argo::json::JsonValue{clamp_u64_to_i64(sections.rodata)});
    sec_obj.emplace("data", argo::json::JsonValue{clamp_u64_to_i64(sections.data)});
    sec_obj.emplace("bss", argo::json::JsonValue{clamp_u64_to_i64(sections.bss)});

    argo::json::JsonValue::Object root;
    root.emplace("schema_version", argo::json::JsonValue{1});
    root.emplace("binary", argo::json::JsonValue{binary_path.string()});
    root.emplace("sections", argo::json::JsonValue{std::move(sec_obj)});

    const std::string encoded =
        argo::json::serialize_json(argo::json::JsonValue{std::move(root)}, /*pretty=*/true) + "\n";
    return argo::fs::write_text_file_atomic(snapshot_path, encoded);
}

[[nodiscard]] argo::json::JsonValue sections_to_json(const SectionSizes& s) {
    argo::json::JsonValue::Object obj;
    obj.emplace("text", argo::json::JsonValue{clamp_u64_to_i64(s.text)});
    obj.emplace("rodata", argo::json::JsonValue{clamp_u64_to_i64(s.rodata)});
    obj.emplace("data", argo::json::JsonValue{clamp_u64_to_i64(s.data)});
    obj.emplace("bss", argo::json::JsonValue{clamp_u64_to_i64(s.bss)});
    return argo::json::JsonValue{std::move(obj)};
}

} // namespace

std::expected<std::uint64_t, std::string> parse_byte_size(std::string_view spec) {
    const std::string_view trimmed = trim_ascii(spec);
    if (trimmed.empty()) {
        return std::unexpected("byte size cannot be empty");
    }
    if (trimmed.front() == '-') {
        return std::unexpected(std::format("byte size '{}' cannot be negative", spec));
    }

    std::size_t digit_end = 0;
    while (digit_end < trimmed.size() && trimmed[digit_end] >= '0' && trimmed[digit_end] <= '9') {
        ++digit_end;
    }
    if (digit_end == 0) {
        return std::unexpected(std::format("invalid byte size '{}': expected integer prefix", spec));
    }

    std::uint64_t base_val = 0;
    const char* const begin = trimmed.data();
    const char* const end = trimmed.data() + digit_end;
    const auto [ptr, ec] = std::from_chars(begin, end, base_val);
    if (ec == std::errc::result_out_of_range) {
        return std::unexpected(std::format("byte size '{}' overflows 64-bit integer", spec));
    }
    if (ec != std::errc{} || ptr != end) {
        return std::unexpected(std::format("invalid byte size '{}'", spec));
    }

    const std::string suffix = to_lower_ascii(trim_ascii(trimmed.substr(digit_end)));
    std::uint64_t multiplier = 1ULL;
    if (suffix.empty() || suffix == "b") {
        multiplier = 1ULL;
    } else if (suffix == "k" || suffix == "kib") {
        multiplier = 1024ULL;
    } else if (suffix == "m" || suffix == "mib") {
        multiplier = 1024ULL * 1024ULL;
    } else if (suffix == "g" || suffix == "gib") {
        multiplier = 1024ULL * 1024ULL * 1024ULL;
    } else {
        return std::unexpected(std::format(
            "invalid byte size suffix '{}' in '{}' (expected B, K/KiB, M/MiB, or G/GiB)",
            trimmed.substr(digit_end), spec));
    }

    if (base_val > std::numeric_limits<std::uint64_t>::max() / multiplier) {
        return std::unexpected(std::format("byte size '{}' overflows 64-bit integer", spec));
    }
    return base_val * multiplier;
}

std::string format_byte_size_short(std::uint64_t bytes) {
    constexpr std::uint64_t kKiB = 1024ULL;
    constexpr std::uint64_t kMiB = 1024ULL * 1024ULL;
    constexpr std::uint64_t kGiB = 1024ULL * 1024ULL * 1024ULL;

    if (bytes >= kGiB) {
        return std::format("{:.1f} GiB", static_cast<double>(bytes) / static_cast<double>(kGiB));
    }
    if (bytes >= kMiB) {
        return std::format("{:.1f} MiB", static_cast<double>(bytes) / static_cast<double>(kMiB));
    }
    if (bytes >= kKiB) {
        return std::format("{:.1f} KiB", static_cast<double>(bytes) / static_cast<double>(kKiB));
    }
    return std::format("{} B", bytes);
}

std::string extract_symbol_namespace(std::string_view demangled) {
    std::string_view s = trim_ascii(demangled);
    if (s.empty()) {
        return "(global)";
    }

    // Strip common Itanium demangler preamble prefixes.
    constexpr std::array<std::string_view, 10> kPrefixes = {
        "construction vtable for ", "covariant return thunk to ", "non-virtual thunk to ",
        "reference temporary for ", "guard variable for ",        "typeinfo name for ",
        "virtual thunk to ",        "typeinfo for ",              "vtable for ",
        "VTT for ",
    };
    bool stripped_prefix = true;
    while (stripped_prefix) {
        stripped_prefix = false;
        for (const std::string_view pfx : kPrefixes) {
            if (s.starts_with(pfx)) {
                s.remove_prefix(pfx.size());
                s = trim_ascii(s);
                stripped_prefix = true;
                break;
            }
        }
    }

    // Step 1: Truncate before the function parameter list `(` at angle_depth == 0.
    constexpr std::string_view kAnonNs = "(anonymous namespace)";
    int angle_depth = 0;
    std::size_t param_pos = s.size();
    for (std::size_t i = 0; i < s.size();) {
        if (angle_depth == 0 && s.substr(i).starts_with(kAnonNs)) {
            i += kAnonNs.size();
            continue;
        }
        if (angle_depth == 0 && starts_with_word(s, i, "operator")) {
            i = skip_operator_token(s, i);
            continue;
        }
        const char c = s[i];
        if (c == '<') {
            ++angle_depth;
        } else if (c == '>' && angle_depth > 0) {
            --angle_depth;
        } else if (c == '(' && angle_depth == 0) {
            param_pos = i;
            break;
        }
        ++i;
    }

    std::string_view head = trim_ascii(s.substr(0, param_pos));
    if (head.empty()) {
        return "(global)";
    }

    // Step 2: Strip optional return type before the last top-level space.
    angle_depth = 0;
    int paren_depth = 0;
    int bracket_depth = 0;
    std::size_t last_ret_space = std::string_view::npos;
    for (std::size_t i = 0; i < head.size();) {
        if (angle_depth == 0 && paren_depth == 0 && bracket_depth == 0 &&
            head.substr(i).starts_with(kAnonNs)) {
            i += kAnonNs.size();
            continue;
        }
        if (angle_depth == 0 && paren_depth == 0 && bracket_depth == 0 &&
            starts_with_word(head, i, "operator")) {
            const std::size_t after_op = skip_operator_token(head, i);
            // Keep `operator new`, `operator delete`, `operator bool`, etc. intact.
            if (after_op == i + std::string_view("operator").size() && after_op < head.size() &&
                head[after_op] == ' ') {
                i = after_op + 1;
                continue;
            }
            i = after_op;
            continue;
        }
        const char c = head[i];
        if (c == '<') {
            ++angle_depth;
        } else if (c == '>' && angle_depth > 0) {
            --angle_depth;
        } else if (c == '(') {
            ++paren_depth;
        } else if (c == ')' && paren_depth > 0) {
            --paren_depth;
        } else if (c == '[') {
            ++bracket_depth;
        } else if (c == ']' && bracket_depth > 0) {
            --bracket_depth;
        } else if (c == ' ' && angle_depth == 0 && paren_depth == 0 && bracket_depth == 0) {
            last_ret_space = i;
        }
        ++i;
    }

    std::string_view sym =
        (last_ret_space != std::string_view::npos) ? head.substr(last_ret_space + 1) : head;
    while (!sym.empty() && (sym.front() == '*' || sym.front() == '&')) {
        sym.remove_prefix(1);
    }
    sym = trim_ascii(sym);
    if (sym.empty()) {
        return "(global)";
    }

    // Step 3: Split `sym` on top-level `::` into path segments.
    std::vector<std::string> parts;
    angle_depth = 0;
    paren_depth = 0;
    bracket_depth = 0;
    std::size_t seg_start = 0;
    for (std::size_t i = 0; i < sym.size();) {
        if (angle_depth == 0 && paren_depth == 0 && bracket_depth == 0 &&
            sym.substr(i).starts_with(kAnonNs)) {
            i += kAnonNs.size();
            continue;
        }
        if (angle_depth == 0 && paren_depth == 0 && bracket_depth == 0 &&
            starts_with_word(sym, i, "operator")) {
            // Everything from `operator` onward belongs to the final symbol name
            // (including conversion operators like `operator std::string`).
            break;
        }
        const char c = sym[i];
        if (c == '<') {
            ++angle_depth;
            ++i;
        } else if (c == '>' && angle_depth > 0) {
            --angle_depth;
            ++i;
        } else if (c == '(') {
            ++paren_depth;
            ++i;
        } else if (c == ')' && paren_depth > 0) {
            --paren_depth;
            ++i;
        } else if (c == '[') {
            ++bracket_depth;
            ++i;
        } else if (c == ']' && bracket_depth > 0) {
            --bracket_depth;
            ++i;
        } else if (c == ':' && i + 1 < sym.size() && sym[i + 1] == ':' && angle_depth == 0 &&
                   paren_depth == 0 && bracket_depth == 0) {
            auto cleaned = clean_namespace_component(sym.substr(seg_start, i - seg_start));
            if (!cleaned.empty()) {
                parts.push_back(std::move(cleaned));
            }
            i += 2;
            seg_start = i;
        } else {
            ++i;
        }
    }
    if (seg_start < sym.size()) {
        auto cleaned = clean_namespace_component(sym.substr(seg_start));
        if (!cleaned.empty()) {
            parts.push_back(std::move(cleaned));
        }
    }

    if (parts.size() <= 1) {
        return "(global)";
    }

    // Drop the final symbol/function name, keeping enclosing namespace/class scope.
    parts.pop_back();
    if (parts.empty()) {
        return "(global)";
    }
    if (parts[0] == "std") {
        return "std";
    }
    if (parts.size() >= 2) {
        return parts[0] + "::" + parts[1];
    }
    return parts[0];
}

SectionSizes parse_size_sysv_output(std::string_view stdout_text) {
    SectionSizes result;
    std::size_t pos = 0;
    while (pos < stdout_text.size()) {
        const std::size_t nl = stdout_text.find('\n', pos);
        const std::size_t end = (nl == std::string_view::npos) ? stdout_text.size() : nl;
        const std::string_view line = trim_ascii(stdout_text.substr(pos, end - pos));
        pos = (nl == std::string_view::npos) ? stdout_text.size() : (nl + 1);

        if (line.empty()) {
            continue;
        }

        // Tokenize first two whitespace-delimited fields: `<section> <size>`.
        std::size_t i = 0;
        while (i < line.size() && line[i] != ' ' && line[i] != '\t') {
            ++i;
        }
        const std::string_view sec_name = line.substr(0, i);
        while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) {
            ++i;
        }
        const std::size_t sz_start = i;
        while (i < line.size() && line[i] != ' ' && line[i] != '\t') {
            ++i;
        }
        const std::string_view sz_tok = line.substr(sz_start, i - sz_start);
        if (sec_name.empty() || sz_tok.empty() || sec_name == "Total" || sec_name == "section") {
            continue;
        }

        std::uint64_t sz = 0;
        int base = 10;
        std::string_view num_sv = sz_tok;
        if (num_sv.size() > 2 && num_sv[0] == '0' && (num_sv[1] == 'x' || num_sv[1] == 'X')) {
            base = 16;
            num_sv.remove_prefix(2);
        }
        const char* const begin = num_sv.data();
        const char* const num_end = num_sv.data() + num_sv.size();
        const auto [ptr, ec] = std::from_chars(begin, num_end, sz, base);
        if (ec != std::errc{} || ptr != num_end) {
            continue;
        }

        if (sec_name == ".text" || sec_name == "__text" || sec_name == "__TEXT,__text") {
            result.text += sz;
        } else if (sec_name == ".rodata" || sec_name == ".rdata" || sec_name == "__const" ||
                   sec_name == "__TEXT,__const") {
            result.rodata += sz;
        } else if (sec_name == ".data" || sec_name == "__data" || sec_name == "__DATA,__data") {
            result.data += sz;
        } else if (sec_name == ".bss" || sec_name == "__bss" || sec_name == "__DATA,__bss") {
            result.bss += sz;
        }
    }
    return result;
}

std::vector<SymbolEntry> parse_nm_text_symbols(std::string_view stdout_text) {
    std::vector<SymbolEntry> symbols;
    std::size_t pos = 0;
    while (pos < stdout_text.size()) {
        const std::size_t nl = stdout_text.find('\n', pos);
        const std::size_t end = (nl == std::string_view::npos) ? stdout_text.size() : nl;
        std::string_view line = stdout_text.substr(pos, end - pos);
        pos = (nl == std::string_view::npos) ? stdout_text.size() : (nl + 1);

        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) {
            line.remove_suffix(1);
        }
        std::size_t i = 0;
        while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) {
            ++i;
        }
        if (i >= line.size()) {
            continue;
        }

        // Field 1: address
        const std::size_t addr_start = i;
        while (i < line.size() && line[i] != ' ' && line[i] != '\t') {
            ++i;
        }
        if (i == addr_start) {
            continue;
        }

        // Field 2: decimal size
        while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) {
            ++i;
        }
        const std::size_t size_start = i;
        while (i < line.size() && line[i] != ' ' && line[i] != '\t') {
            ++i;
        }
        const std::string_view size_tok = line.substr(size_start, i - size_start);
        if (size_tok.empty()) {
            continue;
        }

        // Field 3: single-letter symbol type
        while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) {
            ++i;
        }
        const std::size_t type_start = i;
        while (i < line.size() && line[i] != ' ' && line[i] != '\t') {
            ++i;
        }
        const std::string_view type_tok = line.substr(type_start, i - type_start);
        if (type_tok.size() != 1) {
            continue;
        }
        const char sym_type = type_tok[0];
        if (sym_type != 'T' && sym_type != 't' && sym_type != 'W' && sym_type != 'w') {
            continue;
        }

        // Field 4: remainder of line is the full demangled symbol name (may contain spaces)
        while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) {
            ++i;
        }
        const std::string_view name = trim_ascii(line.substr(i));
        if (name.empty()) {
            continue;
        }

        std::uint64_t sym_size = 0;
        const char* const begin = size_tok.data();
        const char* const num_end = size_tok.data() + size_tok.size();
        const auto [ptr, ec] = std::from_chars(begin, num_end, sym_size, 10);
        if (ec != std::errc{} || ptr != num_end || sym_size == 0) {
            continue;
        }

        SymbolEntry entry;
        entry.name = std::string(name);
        entry.group = extract_symbol_namespace(name);
        entry.size = sym_size;
        entry.pct_text = 0.0;
        symbols.push_back(std::move(entry));
    }

    std::ranges::sort(symbols, [](const SymbolEntry& a, const SymbolEntry& b) {
        if (a.size != b.size) {
            return a.size > b.size;
        }
        return a.name < b.name;
    });
    return symbols;
}

std::expected<BloatReport, std::string>
analyze_binary_bloat(const std::filesystem::path& binary_path, const BloatOptions& opts,
                     argo::process::ProcessRunner& runner,
                     const std::optional<std::filesystem::path>& snapshot_path) {
    if (opts.group_by != "symbol" && opts.group_by != "namespace") {
        return std::unexpected(std::format(
            "invalid group_by '{}' (expected 'symbol' or 'namespace')", opts.group_by));
    }
    if (opts.format != "text" && opts.format != "json") {
        return std::unexpected(
            std::format("invalid format '{}' (expected 'text' or 'json')", opts.format));
    }

    const auto size_candidates = build_tool_candidates("llvm-size", "size");
    const auto size_bin = probe_tool(runner, size_candidates, "llvm-size/size");
    if (!size_bin) {
        return std::unexpected(size_bin.error());
    }

    argo::process::CommandSpec size_spec;
    size_spec.args = {*size_bin, "-A", binary_path.string()};
    size_spec.capture_output = true;
    size_spec.capture_stderr_separately = true;
    const auto size_res = runner.run(size_spec);
    if (!size_res) {
        return std::unexpected(std::format("failed to run '{}' on '{}': {}", *size_bin,
                                           binary_path.string(), size_res.error()));
    }
    if (size_res->exit_code != 0) {
        return std::unexpected(std::format("'{}' exited with code {} on '{}': {}", *size_bin,
                                           size_res->exit_code, binary_path.string(),
                                           trim_ascii(size_res->output)));
    }

    const std::string_view size_stdout = extract_stdout(*size_res);
    const bool is_pe_coff = looks_like_pe_coff(binary_path, size_stdout);

    BloatReport report;
    report.binary = binary_path;
    report.sections = parse_size_sysv_output(size_stdout);

    constexpr std::string_view kPeNoSymbolSizeNote =
        "note: per-symbol size breakdown is unavailable for PE/COFF binaries "
        "(per-symbol sizes require ELF/DWARF); reporting section sizes only";

    std::vector<SymbolEntry> all_symbols;
    const auto nm_candidates = build_tool_candidates("llvm-nm", "nm");
    const auto nm_bin = probe_tool(runner, nm_candidates, "llvm-nm/nm");
    if (!nm_bin) {
#ifdef _WIN32
        report.notes.emplace_back(kPeNoSymbolSizeNote);
#else
        if (is_pe_coff) {
            report.notes.emplace_back(kPeNoSymbolSizeNote);
        } else {
            return std::unexpected(nm_bin.error());
        }
#endif
    } else {
        argo::process::CommandSpec nm_spec;
        const std::size_t nm_sep = nm_bin->find_last_of("/\\");
        const std::string nm_fname = to_lower_ascii(
            (nm_sep == std::string::npos) ? std::string_view(*nm_bin)
                                          : std::string_view(*nm_bin).substr(nm_sep + 1));
        const std::string demangle_flag = nm_fname.starts_with("llvm-nm") ? "--demangle" : "-C";
        nm_spec.args = {*nm_bin,     demangle_flag, "--size-sort",
                        "--radix=d", "--print-size", binary_path.string()};
        nm_spec.capture_output = true;
        nm_spec.capture_stderr_separately = true;
        const auto nm_res = runner.run(nm_spec);
        if (!nm_res) {
            if (is_pe_coff) {
                report.notes.emplace_back(kPeNoSymbolSizeNote);
            } else {
                return std::unexpected(std::format("failed to run '{}' on '{}': {}", *nm_bin,
                                                   binary_path.string(), nm_res.error()));
            }
        } else if (nm_res->exit_code != 0) {
            if (is_pe_coff) {
                report.notes.emplace_back(kPeNoSymbolSizeNote);
            } else {
                return std::unexpected(std::format("'{}' exited with code {} on '{}': {}", *nm_bin,
                                                   nm_res->exit_code, binary_path.string(),
                                                   trim_ascii(nm_res->output)));
            }
        } else {
            all_symbols = parse_nm_text_symbols(extract_stdout(*nm_res));
            if (all_symbols.empty() && is_pe_coff) {
                report.notes.emplace_back(kPeNoSymbolSizeNote);
            }
        }
    }

    report.total_text_symbols = all_symbols.size();

    std::uint64_t total_sym_bytes = 0;
    for (const auto& sym : all_symbols) {
        total_sym_bytes += sym.size;
        if (opts.warn_symbol_size.has_value() && sym.size > *opts.warn_symbol_size) {
            ++report.warn_exceeded_count;
        }
        if (opts.max_symbol_size.has_value() && sym.size > *opts.max_symbol_size) {
            ++report.max_exceeded_count;
        }
    }

    const std::uint64_t denom = (report.sections.text > 0) ? report.sections.text : total_sym_bytes;

    std::vector<SymbolEntry> ranked;
    if (opts.group_by == "namespace") {
        std::map<std::string, std::uint64_t, std::less<>> grouped;
        for (const auto& sym : all_symbols) {
            grouped[sym.group] += sym.size;
        }
        ranked.reserve(grouped.size());
        for (const auto& [ns, sz] : grouped) {
            SymbolEntry entry;
            entry.name = ns;
            entry.group = ns;
            entry.size = sz;
            entry.pct_text =
                (denom > 0) ? (100.0 * static_cast<double>(sz) / static_cast<double>(denom)) : 0.0;
            ranked.push_back(std::move(entry));
        }
        std::ranges::sort(ranked, [](const SymbolEntry& a, const SymbolEntry& b) {
            if (a.size != b.size) {
                return a.size > b.size;
            }
            return a.name < b.name;
        });
    } else {
        ranked = std::move(all_symbols);
        for (auto& sym : ranked) {
            sym.pct_text = (denom > 0)
                               ? (100.0 * static_cast<double>(sym.size) / static_cast<double>(denom))
                               : 0.0;
        }
    }

    if (ranked.size() > opts.top_n) {
        ranked.resize(opts.top_n);
    }
    report.top_symbols = std::move(ranked);

    if (snapshot_path.has_value()) {
        report.previous_sections = load_section_snapshot(*snapshot_path);
        if (auto saved = save_section_snapshot(*snapshot_path, binary_path, report.sections);
            !saved) {
            return std::unexpected(std::move(saved.error()));
        }
    }

    return report;
}

std::string format_bloat_text(const BloatReport& report, const BloatOptions& opts) {
    std::string out;
    out += std::format("Binary bloat report: {}\n", report.binary.string());

    const bool has_prev = report.previous_sections.has_value();
    if (has_prev) {
        out += std::format("{:<10}  {:>12}  {:>12}\n", "Section", "Size", "Delta");
        out += "----------  ------------  ------------\n";
    } else {
        out += std::format("{:<10}  {:>12}\n", "Section", "Size");
        out += "----------  ------------\n";
    }

    auto append_section_row = [&](std::string_view label, std::uint64_t curr, std::uint64_t prev) {
        if (has_prev) {
            out += std::format("{:<10}  {:>12}  {:>12}\n", label, format_byte_size_short(curr),
                               format_signed_byte_delta(curr, prev));
        } else {
            out += std::format("{:<10}  {:>12}\n", label, format_byte_size_short(curr));
        }
    };

    const SectionSizes prev = report.previous_sections.value_or(SectionSizes{});
    append_section_row(".text", report.sections.text, prev.text);
    append_section_row(".rodata", report.sections.rodata, prev.rodata);
    append_section_row(".data", report.sections.data, prev.data);
    append_section_row(".bss", report.sections.bss, prev.bss);
    append_section_row("Total", total_section_bytes(report.sections), total_section_bytes(prev));

    if (report.top_symbols.empty() && !report.notes.empty()) {
        out += "\n";
        for (const auto& note : report.notes) {
            out += note;
            out.push_back('\n');
        }
    } else {
        const std::string_view kind = (opts.group_by == "namespace") ? "namespaces" : "symbols";
        out += std::format("\nTop {} {} (of {} text symbols):\n", report.top_symbols.size(), kind,
                           report.total_text_symbols);
        out += std::format("{:>12}  {:>7}  {}\n", "Size", "%.text",
                           (opts.group_by == "namespace") ? "Namespace" : "Symbol");
        out += "------------  -------  ----------------------------------------\n";

        for (const auto& entry : report.top_symbols) {
            std::string_view tag;
            if (opts.group_by == "symbol") {
                if (opts.max_symbol_size.has_value() && entry.size > *opts.max_symbol_size) {
                    tag = " [MAX]";
                } else if (opts.warn_symbol_size.has_value() &&
                           entry.size > *opts.warn_symbol_size) {
                    tag = " [WARN]";
                }
            }
            out += std::format("{:>12}  {:>6.2f}%  {}{}\n", format_byte_size_short(entry.size),
                               entry.pct_text, entry.name, tag);
        }

        for (const auto& note : report.notes) {
            out += note;
            out.push_back('\n');
        }
    }

    if (opts.warn_symbol_size.has_value() && report.warn_exceeded_count > 0) {
        out += std::format("warning: {} symbol(s) exceed --warn-symbol-size ({})\n",
                           report.warn_exceeded_count,
                           format_byte_size_short(*opts.warn_symbol_size));
    }
    if (opts.max_symbol_size.has_value() && report.max_exceeded_count > 0) {
        out += std::format("error: {} symbol(s) exceed --max-symbol-size ({})\n",
                           report.max_exceeded_count,
                           format_byte_size_short(*opts.max_symbol_size));
    }
    return out;
}

std::string format_bloat_json(const BloatReport& report, const BloatOptions& opts) {
    argo::json::JsonValue::Object root;
    root.emplace("schema_version", argo::json::JsonValue{1});
    root.emplace("binary", argo::json::JsonValue{report.binary.string()});
    root.emplace("group_by", argo::json::JsonValue{opts.group_by});
    root.emplace("top_n", argo::json::JsonValue{static_cast<std::int64_t>(opts.top_n)});
    root.emplace("sections", sections_to_json(report.sections));

    if (report.previous_sections.has_value()) {
        root.emplace("previous_sections", sections_to_json(*report.previous_sections));
        argo::json::JsonValue::Object deltas;
        deltas.emplace("text", argo::json::JsonValue{signed_byte_delta(
                                   report.sections.text, report.previous_sections->text)});
        deltas.emplace("rodata", argo::json::JsonValue{signed_byte_delta(
                                     report.sections.rodata, report.previous_sections->rodata)});
        deltas.emplace("data", argo::json::JsonValue{signed_byte_delta(
                                   report.sections.data, report.previous_sections->data)});
        deltas.emplace("bss", argo::json::JsonValue{signed_byte_delta(
                                  report.sections.bss, report.previous_sections->bss)});
        root.emplace("section_deltas", argo::json::JsonValue{std::move(deltas)});
    } else {
        root.emplace("previous_sections", argo::json::JsonValue{nullptr});
        root.emplace("section_deltas", argo::json::JsonValue{nullptr});
    }

    root.emplace("total_text_symbols",
                 argo::json::JsonValue{static_cast<std::int64_t>(report.total_text_symbols)});
    if (opts.warn_symbol_size.has_value()) {
        root.emplace("warn_symbol_size",
                     argo::json::JsonValue{clamp_u64_to_i64(*opts.warn_symbol_size)});
    } else {
        root.emplace("warn_symbol_size", argo::json::JsonValue{nullptr});
    }
    if (opts.max_symbol_size.has_value()) {
        root.emplace("max_symbol_size",
                     argo::json::JsonValue{clamp_u64_to_i64(*opts.max_symbol_size)});
    } else {
        root.emplace("max_symbol_size", argo::json::JsonValue{nullptr});
    }
    root.emplace("warn_exceeded_count",
                 argo::json::JsonValue{static_cast<std::int64_t>(report.warn_exceeded_count)});
    root.emplace("max_exceeded_count",
                 argo::json::JsonValue{static_cast<std::int64_t>(report.max_exceeded_count)});

    argo::json::JsonValue::Array syms_arr;
    syms_arr.reserve(report.top_symbols.size());
    for (const auto& entry : report.top_symbols) {
        argo::json::JsonValue::Object item;
        item.emplace("name", argo::json::JsonValue{entry.name});
        item.emplace("group", argo::json::JsonValue{entry.group});
        item.emplace("size", argo::json::JsonValue{clamp_u64_to_i64(entry.size)});
        item.emplace("pct_text", argo::json::JsonValue{entry.pct_text});
        syms_arr.emplace_back(std::move(item));
    }
    root.emplace("top_symbols", argo::json::JsonValue{std::move(syms_arr)});

    argo::json::JsonValue::Array notes_arr;
    notes_arr.reserve(report.notes.size());
    for (const auto& note : report.notes) {
        notes_arr.emplace_back(note);
    }
    root.emplace("notes", argo::json::JsonValue{std::move(notes_arr)});

    return argo::json::serialize_json(argo::json::JsonValue{std::move(root)}, /*pretty=*/true) +
           "\n";
}

} // namespace argo::build
