import std;
import argo.test;
import argo.json;

int main() {
    argo::test::Context ctx;
    using argo::json::JsonValue;

    // 1. Primitives
    {
        const auto v_null = argo::json::parse_json("  null \n");
        ctx.expect(v_null.has_value() && v_null->is_null(), "parses null");

        const auto v_true = argo::json::parse_json("true");
        ctx.expect(v_true.has_value() && v_true->as_bool() != nullptr && *v_true->as_bool(),
                   "parses true");

        const auto v_false = argo::json::parse_json("false");
        ctx.expect(v_false.has_value() && v_false->as_bool() != nullptr && !*v_false->as_bool(),
                   "parses false");

        const auto v_int = argo::json::parse_json("-42");
        ctx.expect(v_int.has_value() && v_int->as_int() != nullptr, "parses negative integer");
        if (v_int && v_int->as_int() != nullptr) {
            ctx.expect_eq(*v_int->as_int(), std::int64_t{-42}, "int value == -42");
        }

        const auto v_max = argo::json::parse_json("9223372036854775807");
        ctx.expect(v_max.has_value() && v_max->as_int() != nullptr, "parses INT64_MAX");
        if (v_max && v_max->as_int() != nullptr) {
            ctx.expect_eq(*v_max->as_int(), std::numeric_limits<std::int64_t>::max(),
                          "INT64_MAX exact");
        }

        const auto v_min = argo::json::parse_json("-9223372036854775808");
        ctx.expect(v_min.has_value() && v_min->as_int() != nullptr, "parses INT64_MIN");
        if (v_min && v_min->as_int() != nullptr) {
            ctx.expect_eq(*v_min->as_int(), std::numeric_limits<std::int64_t>::min(),
                          "INT64_MIN exact");
        }

        const auto v_big = argo::json::parse_json("99999999999999999999999");
        ctx.expect(v_big.has_value() && v_big->is_double(), "overflowing int falls back to double");

        const auto v_flt = argo::json::parse_json("3.25e-2");
        ctx.expect(v_flt.has_value() && v_flt->as_double() != nullptr, "parses scientific float");
        if (v_flt && v_flt->as_double() != nullptr) {
            ctx.expect(std::abs(*v_flt->as_double() - 0.0325) < 1e-12, "float value matches");
        }
    }

    // 2. String escapes, Unicode BMP, and UTF-16 surrogate pairs
    {
        const auto s = argo::json::parse_json(R"("hello\n\"world\"\\\/\b\f\r\t")");
        ctx.expect(s.has_value() && s->as_string() != nullptr, "parses standard escapes");
        if (s && s->as_string() != nullptr) {
            ctx.expect_eq(*s->as_string(), std::string("hello\n\"world\"\\/\b\f\r\t"),
                          "standard escapes decoded");
        }

        // BMP: \u0041 ('A'), \u00e9 (UTF-8: C3 A9), \u4e2d (UTF-8: E4 B8 AD)
        const auto bmp = argo::json::parse_json(R"("\u0041\u00e9\u4e2d")");
        ctx.expect(bmp.has_value() && bmp->as_string() != nullptr, "parses BMP \\uXXXX");
        if (bmp && bmp->as_string() != nullptr) {
            const std::string expected = "A\xc3\xa9\xe4\xb8\xad";
            ctx.expect_eq(*bmp->as_string(), expected, "BMP UTF-8 bytes exact");
        }

        // Surrogate pairs:
        // U+1F600 (😀) = \uD83D\uDE00 -> F0 9F 98 80
        // U+1D11E (𝄞) = \uD834\uDD1E -> F0 9D 84 9E
        const auto surr = argo::json::parse_json(R"("\uD83D\uDE00-\uD834\uDD1E")");
        ctx.expect(surr.has_value() && surr->as_string() != nullptr,
                   "parses UTF-16 surrogate pairs");
        if (surr && surr->as_string() != nullptr) {
            const std::string expected = "\xf0\x9f\x98\x80-\xf0\x9d\x84\x9e";
            ctx.expect_eq(*surr->as_string(), expected, "surrogate pairs decoded to 4-byte UTF-8");
        }
    }

    // 3. Nested containers, P1689R5-like object, deterministic sorted-key serialization &
    // round-trip
    {
        const std::string sample = R"({
            "z_last": [1, 2.5, true, false, null, {"b": "two", "a": "one"}],
            "a_first": "value",
            "m_mid": {"empty_arr": [], "empty_obj": {}, "ctrl": "\u0001\u001f"}
        })";

        const auto parsed = argo::json::parse_json(sample);
        ctx.expect(parsed.has_value() && parsed->is_object(), "parses complex nested JSON");
        if (parsed) {
            const auto* first = parsed->find("a_first");
            ctx.expect(first != nullptr && first->as_string() != nullptr &&
                           *first->as_string() == "value",
                       "find() locates object field");
            ctx.expect(parsed->find("missing") == nullptr, "find() returns nullptr on missing key");

            const std::string compact = argo::json::serialize_json(*parsed, /*pretty=*/false);
            const std::string expected_compact =
                R"({"a_first":"value","m_mid":{"ctrl":"\u0001\u001f","empty_arr":[],"empty_obj":{}},"z_last":[1,2.5,true,false,null,{"a":"one","b":"two"}]})";
            ctx.expect_eq(compact, expected_compact,
                          "compact serialization is deterministic with sorted keys");

            const auto rt_compact = argo::json::parse_json(compact);
            ctx.expect(rt_compact.has_value() && *rt_compact == *parsed,
                       "compact serialize -> parse round-trip preserves equality");

            const std::string pretty = argo::json::serialize_json(*parsed, /*pretty=*/true);
            ctx.expect(pretty.find('\n') != std::string::npos, "pretty output contains newlines");
            const auto rt_pretty = argo::json::parse_json(pretty);
            ctx.expect(rt_pretty.has_value() && *rt_pretty == *parsed,
                       "pretty serialize -> parse round-trip preserves equality");

            // Double whole number preserves double type across round-trip.
            const JsonValue dbl_val{2.0};
            const std::string dbl_str = argo::json::serialize_json(dbl_val);
            ctx.expect_eq(dbl_str, std::string("2.0"), "double 2.0 serializes with .0");
            const auto dbl_rt = argo::json::parse_json(dbl_str);
            ctx.expect(dbl_rt.has_value() && dbl_rt->is_double(),
                       "double 2.0 round-trips as double");
        }
    }

    // 4. Nesting depth boundary: depth == 128 allowed, depth == 129 rejected
    {
        auto make_nested_arrays = [](std::size_t depth) {
            return std::string(depth, '[') + "0" + std::string(depth, ']');
        };
        const auto depth_128 = argo::json::parse_json(make_nested_arrays(128));
        ctx.expect(depth_128.has_value(), "nesting depth 128 is accepted");

        const auto depth_129 = argo::json::parse_json(make_nested_arrays(129));
        ctx.expect(!depth_129.has_value(), "nesting depth 129 (arrays) is rejected");

        std::string deep_obj;
        for (std::size_t i = 0; i < 129; ++i) {
            deep_obj += R"({"a":)";
        }
        deep_obj += "1";
        deep_obj.append(129, '}');
        const auto obj_129 = argo::json::parse_json(deep_obj);
        ctx.expect(!obj_129.has_value(), "nesting depth 129 (objects) is rejected");
    }

    // 5. Malformed / adversarial inputs rejected cleanly
    const std::vector<std::pair<std::string_view, std::string_view>> bad_cases = {
        {"", "empty input"},
        {"   \t\n ", "whitespace-only input"},
        {"true false", "trailing tokens"},
        {"[1, 2,]", "trailing comma in array"},
        {R"({"a": 1,})", "trailing comma in object"},
        {"01", "leading zero"},
        {"-01", "negative leading zero"},
        {"+1", "leading plus"},
        {"1.", "trailing decimal without digits"},
        {".5", "leading decimal without integer"},
        {"1e", "empty exponent"},
        {"1e+", "signed empty exponent"},
        {"1e9999", "overflowing float exponent"},
        {"\"unterminated", "unterminated string"},
        {"\"raw\nnewline\"", "unescaped control character"},
        {R"("\q")", "invalid escape sequence"},
        {R"("\u12")", "truncated unicode escape"},
        {R"("\u123G")", "invalid hex digit in unicode escape"},
        {R"("\uD83D")", "unpaired high surrogate at end of string"},
        {R"("\uD83Dabc")", "unpaired high surrogate followed by text"},
        {R"("\uD83D\u0041")", "high surrogate followed by non-low surrogate"},
        {R"("\uDE00")", "lone low surrogate"},
        {"[1, 2", "unterminated array"},
        {R"({"a": 1)", "unterminated object"},
        {"{1: 2}", "non-string object key"},
        {R"({"a" 1})", "missing colon in object"},
        {"tru", "truncated literal"},
    };
    for (const auto& [input, label] : bad_cases) {
        const auto res = argo::json::parse_json(input);
        ctx.expect(!res.has_value(), label);
    }

    return ctx.summary();
}
