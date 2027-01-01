export module argo.json;

import std;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.json`)
// Pure ISO C++23 RFC 8259 JSON parser and deterministic sorted-key serializer.
// Supports UTF-16 surrogate pair decoding and enforces a strict nesting depth
// limit (<= 128) to prevent stack overflow on malicious inputs.
// ---------------------------------------------------------------------------

export namespace argo::json {

struct JsonValue {
    using Array = std::vector<JsonValue>;
    using Object = std::map<std::string, JsonValue, std::less<>>;
    using Storage =
        std::variant<std::nullptr_t, bool, std::int64_t, double, std::string, Array, Object>;

    Storage data{nullptr};

    JsonValue() = default;
    JsonValue(std::nullptr_t) noexcept : data(nullptr) {}
    JsonValue(bool v) noexcept : data(v) {}
    JsonValue(std::int64_t v) noexcept : data(v) {}
    JsonValue(int v) noexcept : data(static_cast<std::int64_t>(v)) {}
    JsonValue(double v) noexcept : data(v) {}
    JsonValue(std::string v) noexcept : data(std::move(v)) {}
    JsonValue(const char* v) : data(std::string(v)) {}
    JsonValue(std::string_view v) : data(std::string(v)) {}
    JsonValue(Array v) noexcept : data(std::move(v)) {}
    JsonValue(Object v) noexcept : data(std::move(v)) {}

    [[nodiscard]] bool is_null() const noexcept;
    [[nodiscard]] bool is_bool() const noexcept;
    [[nodiscard]] bool is_int() const noexcept;
    [[nodiscard]] bool is_double() const noexcept;
    [[nodiscard]] bool is_number() const noexcept;
    [[nodiscard]] bool is_string() const noexcept;
    [[nodiscard]] bool is_array() const noexcept;
    [[nodiscard]] bool is_object() const noexcept;

    [[nodiscard]] const bool* as_bool() const noexcept;
    [[nodiscard]] const std::int64_t* as_int() const noexcept;
    [[nodiscard]] const double* as_double() const noexcept;
    [[nodiscard]] std::optional<double> as_number() const noexcept;
    [[nodiscard]] const std::string* as_string() const noexcept;
    [[nodiscard]] const Array* as_array() const noexcept;
    [[nodiscard]] const Object* as_object() const noexcept;

    // Convenience lookup on object values; returns nullptr if not an object or absent.
    [[nodiscard]] const JsonValue* find(std::string_view key) const noexcept;

    [[nodiscard]] bool operator==(const JsonValue& other) const;
};

// Parses a single RFC 8259 JSON value from `input`.
[[nodiscard]] std::expected<JsonValue, std::string> parse_json(std::string_view input);

// Serializes `value` deterministically (object keys in lexicographical order).
// When `pretty == true`, indents nested containers with 2 spaces per level.
[[nodiscard]] std::string serialize_json(const JsonValue& value, bool pretty = false);

} // namespace argo::json

// ---------------------------------------------------------------------------
// Implementations
// ---------------------------------------------------------------------------

namespace argo::json {

bool JsonValue::is_null() const noexcept {
    return std::holds_alternative<std::nullptr_t>(data);
}
bool JsonValue::is_bool() const noexcept {
    return std::holds_alternative<bool>(data);
}
bool JsonValue::is_int() const noexcept {
    return std::holds_alternative<std::int64_t>(data);
}
bool JsonValue::is_double() const noexcept {
    return std::holds_alternative<double>(data);
}
bool JsonValue::is_number() const noexcept {
    return is_int() || is_double();
}
bool JsonValue::is_string() const noexcept {
    return std::holds_alternative<std::string>(data);
}
bool JsonValue::is_array() const noexcept {
    return std::holds_alternative<Array>(data);
}
bool JsonValue::is_object() const noexcept {
    return std::holds_alternative<Object>(data);
}

const bool* JsonValue::as_bool() const noexcept {
    return std::get_if<bool>(&data);
}
const std::int64_t* JsonValue::as_int() const noexcept {
    return std::get_if<std::int64_t>(&data);
}
const double* JsonValue::as_double() const noexcept {
    return std::get_if<double>(&data);
}
std::optional<double> JsonValue::as_number() const noexcept {
    if (const auto* i = std::get_if<std::int64_t>(&data)) {
        return static_cast<double>(*i);
    }
    if (const auto* d = std::get_if<double>(&data)) {
        return *d;
    }
    return std::nullopt;
}
const std::string* JsonValue::as_string() const noexcept {
    return std::get_if<std::string>(&data);
}
const JsonValue::Array* JsonValue::as_array() const noexcept {
    return std::get_if<Array>(&data);
}
const JsonValue::Object* JsonValue::as_object() const noexcept {
    return std::get_if<Object>(&data);
}

const JsonValue* JsonValue::find(std::string_view key) const noexcept {
    const auto* obj = as_object();
    if (obj == nullptr) {
        return nullptr;
    }
    const auto it = obj->find(key);
    if (it == obj->end()) {
        return nullptr;
    }
    return &it->second;
}

bool JsonValue::operator==(const JsonValue& other) const {
    return data == other.data;
}

namespace {

constexpr std::size_t kMaxNestingDepth = 128;

[[nodiscard]] std::optional<std::uint32_t> hex_value(char c) noexcept {
    if (c >= '0' && c <= '9') {
        return static_cast<std::uint32_t>(c - '0');
    }
    if (c >= 'a' && c <= 'f') {
        return 10u + static_cast<std::uint32_t>(c - 'a');
    }
    if (c >= 'A' && c <= 'F') {
        return 10u + static_cast<std::uint32_t>(c - 'A');
    }
    return std::nullopt;
}

void append_utf8(std::string& out, std::uint32_t cp) {
    if (cp <= 0x7fu) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7ffu) {
        out.push_back(static_cast<char>(0xc0u | (cp >> 6u)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3fu)));
    } else if (cp <= 0xffffu) {
        out.push_back(static_cast<char>(0xe0u | (cp >> 12u)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6u) & 0x3fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3fu)));
    } else {
        out.push_back(static_cast<char>(0xf0u | (cp >> 18u)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12u) & 0x3fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6u) & 0x3fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3fu)));
    }
}

class Parser {
  public:
    explicit Parser(std::string_view src) noexcept : src_(src) {}

    [[nodiscard]] std::expected<JsonValue, std::string> parse_root() {
        skip_ws();
        if (eof()) {
            return fail("empty JSON input");
        }
        auto val = parse_value();
        if (!val) {
            return std::unexpected(std::move(val.error()));
        }
        skip_ws();
        if (!eof()) {
            return fail("unexpected trailing characters");
        }
        return val;
    }

  private:
    [[nodiscard]] bool eof() const noexcept {
        return pos_ >= src_.size();
    }

    [[nodiscard]] char peek() const noexcept {
        return src_[pos_];
    }

    char advance() noexcept {
        const char c = src_[pos_++];
        if (c == '\n') {
            ++line_;
        }
        return c;
    }

    void skip_ws() noexcept {
        while (!eof()) {
            const char c = peek();
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                advance();
            } else {
                break;
            }
        }
    }

    [[nodiscard]] std::unexpected<std::string> fail(std::string_view msg) const {
        return std::unexpected(std::format("JSON line {}: {}", line_, msg));
    }

    [[nodiscard]] std::expected<JsonValue, std::string> parse_value() {
        skip_ws();
        if (eof()) {
            return fail("unexpected end of input");
        }
        const char c = peek();
        if (c == 'n') {
            return parse_literal("null", JsonValue{nullptr});
        }
        if (c == 't') {
            return parse_literal("true", JsonValue{true});
        }
        if (c == 'f') {
            return parse_literal("false", JsonValue{false});
        }
        if (c == '"') {
            auto s = parse_string();
            if (!s) {
                return std::unexpected(std::move(s.error()));
            }
            return JsonValue{std::move(*s)};
        }
        if (c == '[') {
            return parse_array();
        }
        if (c == '{') {
            return parse_object();
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            return parse_number();
        }
        return fail("unexpected character");
    }

    [[nodiscard]] std::expected<JsonValue, std::string> parse_literal(std::string_view lit,
                                                                      JsonValue value) {
        if (src_.substr(pos_, lit.size()) != lit) {
            return fail(std::format("invalid literal (expected '{}')", lit));
        }
        pos_ += lit.size();
        return value;
    }

    [[nodiscard]] std::expected<std::uint32_t, std::string> parse_hex4() {
        if (pos_ + 4 > src_.size()) {
            return fail("truncated \\uXXXX escape");
        }
        std::uint32_t value = 0;
        for (std::size_t i = 0; i < 4; ++i) {
            const auto digit = hex_value(src_[pos_ + i]);
            if (!digit) {
                return fail("invalid hex digit in \\uXXXX escape");
            }
            value = (value << 4u) | *digit;
        }
        pos_ += 4;
        return value;
    }

    [[nodiscard]] std::expected<std::string, std::string> parse_string() {
        if (eof() || peek() != '"') {
            return fail("expected '\"'");
        }
        advance(); // consume opening '"'

        std::string out;
        while (!eof()) {
            const char c = advance();
            if (c == '"') {
                return out;
            }
            const auto byte = static_cast<unsigned char>(c);
            if (byte < 0x20u) {
                return fail("unescaped control character in string");
            }
            if (c != '\\') {
                out.push_back(c);
                continue;
            }

            if (eof()) {
                return fail("unterminated escape sequence");
            }
            const char esc = advance();
            switch (esc) {
            case '"':
                out.push_back('"');
                break;
            case '\\':
                out.push_back('\\');
                break;
            case '/':
                out.push_back('/');
                break;
            case 'b':
                out.push_back('\b');
                break;
            case 'f':
                out.push_back('\f');
                break;
            case 'n':
                out.push_back('\n');
                break;
            case 'r':
                out.push_back('\r');
                break;
            case 't':
                out.push_back('\t');
                break;
            case 'u': {
                const auto first = parse_hex4();
                if (!first) {
                    return std::unexpected(first.error());
                }
                const std::uint32_t unit1 = *first;
                if (unit1 >= 0xd800u && unit1 <= 0xdbffu) {
                    // High surrogate: must be immediately followed by a low surrogate
                    // \uDC00..\uDFFF.
                    if (pos_ + 2 > src_.size() || src_[pos_] != '\\' || src_[pos_ + 1] != 'u') {
                        return fail("unpaired UTF-16 high surrogate");
                    }
                    pos_ += 2;
                    const auto second = parse_hex4();
                    if (!second) {
                        return std::unexpected(second.error());
                    }
                    const std::uint32_t unit2 = *second;
                    if (unit2 < 0xdc00u || unit2 > 0xdfffu) {
                        return fail("invalid UTF-16 low surrogate after high surrogate");
                    }
                    const std::uint32_t cp =
                        0x10000u + (((unit1 - 0xd800u) << 10u) | (unit2 - 0xdc00u));
                    append_utf8(out, cp);
                } else if (unit1 >= 0xdc00u && unit1 <= 0xdfffu) {
                    return fail("unexpected lone UTF-16 low surrogate");
                } else {
                    append_utf8(out, unit1);
                }
                break;
            }
            default:
                return fail("invalid escape sequence");
            }
        }
        return fail("unterminated string");
    }

    [[nodiscard]] std::expected<JsonValue, std::string> parse_number() {
        const std::size_t start = pos_;
        bool is_float = false;

        if (!eof() && peek() == '-') {
            advance();
        }
        if (eof()) {
            return fail("incomplete number");
        }

        if (peek() == '0') {
            advance();
            if (!eof() && peek() >= '0' && peek() <= '9') {
                return fail("leading zeros are not allowed in JSON numbers");
            }
        } else if (peek() >= '1' && peek() <= '9') {
            while (!eof() && peek() >= '0' && peek() <= '9') {
                advance();
            }
        } else {
            return fail("invalid number");
        }

        if (!eof() && peek() == '.') {
            is_float = true;
            advance();
            if (eof() || peek() < '0' || peek() > '9') {
                return fail("expected digit after decimal point");
            }
            while (!eof() && peek() >= '0' && peek() <= '9') {
                advance();
            }
        }

        if (!eof() && (peek() == 'e' || peek() == 'E')) {
            is_float = true;
            advance();
            if (!eof() && (peek() == '+' || peek() == '-')) {
                advance();
            }
            if (eof() || peek() < '0' || peek() > '9') {
                return fail("expected digit in exponent");
            }
            while (!eof() && peek() >= '0' && peek() <= '9') {
                advance();
            }
        }

        const char* begin = src_.data() + start;
        const char* end = src_.data() + pos_;

        if (!is_float) {
            std::int64_t ival = 0;
            const auto res = std::from_chars(begin, end, ival);
            if (res.ec == std::errc{} && res.ptr == end) {
                return JsonValue{ival};
            }
            if (res.ec != std::errc::result_out_of_range) {
                return fail("failed to parse integer");
            }
            // Fall through to double on int64_t overflow.
        }

        double dval = 0.0;
        const auto res = std::from_chars(begin, end, dval);
        if (res.ec != std::errc{} || res.ptr != end || !std::isfinite(dval)) {
            return fail("number out of range");
        }
        return JsonValue{dval};
    }

    [[nodiscard]] std::expected<JsonValue, std::string> parse_array() {
        if (depth_ >= kMaxNestingDepth) {
            return fail("JSON nesting depth exceeds maximum of 128");
        }
        ++depth_;
        advance(); // consume '['
        skip_ws();

        JsonValue::Array arr;
        if (!eof() && peek() == ']') {
            advance();
            --depth_;
            return JsonValue{std::move(arr)};
        }

        while (true) {
            auto elem = parse_value();
            if (!elem) {
                --depth_;
                return std::unexpected(std::move(elem.error()));
            }
            arr.push_back(std::move(*elem));
            skip_ws();
            if (eof()) {
                --depth_;
                return fail("unterminated array");
            }
            if (peek() == ',') {
                advance();
                skip_ws();
                if (!eof() && peek() == ']') {
                    --depth_;
                    return fail("trailing comma in array");
                }
                continue;
            }
            if (peek() == ']') {
                advance();
                --depth_;
                return JsonValue{std::move(arr)};
            }
            --depth_;
            return fail("expected ',' or ']' in array");
        }
    }

    [[nodiscard]] std::expected<JsonValue, std::string> parse_object() {
        if (depth_ >= kMaxNestingDepth) {
            return fail("JSON nesting depth exceeds maximum of 128");
        }
        ++depth_;
        advance(); // consume '{'
        skip_ws();

        JsonValue::Object obj;
        if (!eof() && peek() == '}') {
            advance();
            --depth_;
            return JsonValue{std::move(obj)};
        }

        while (true) {
            skip_ws();
            if (eof() || peek() != '"') {
                --depth_;
                return fail("expected string key in object");
            }
            auto key = parse_string();
            if (!key) {
                --depth_;
                return std::unexpected(std::move(key.error()));
            }
            skip_ws();
            if (eof() || peek() != ':') {
                --depth_;
                return fail("expected ':' after object key");
            }
            advance();
            auto val = parse_value();
            if (!val) {
                --depth_;
                return std::unexpected(std::move(val.error()));
            }
            obj.insert_or_assign(std::move(*key), std::move(*val));
            skip_ws();
            if (eof()) {
                --depth_;
                return fail("unterminated object");
            }
            if (peek() == ',') {
                advance();
                skip_ws();
                if (!eof() && peek() == '}') {
                    --depth_;
                    return fail("trailing comma in object");
                }
                continue;
            }
            if (peek() == '}') {
                advance();
                --depth_;
                return JsonValue{std::move(obj)};
            }
            --depth_;
            return fail("expected ',' or '}' in object");
        }
    }

    std::string_view src_;
    std::size_t pos_ = 0;
    std::size_t line_ = 1;
    std::size_t depth_ = 0;
};

void append_escaped_string(std::string& out, std::string_view text) {
    constexpr std::string_view kHex = "0123456789abcdef";
    out.push_back('"');
    for (const char c : text) {
        const auto byte = static_cast<unsigned char>(c);
        switch (c) {
        case '"':
            out += R"(\")";
            break;
        case '\\':
            out += R"(\\)";
            break;
        case '\b':
            out += R"(\b)";
            break;
        case '\f':
            out += R"(\f)";
            break;
        case '\n':
            out += R"(\n)";
            break;
        case '\r':
            out += R"(\r)";
            break;
        case '\t':
            out += R"(\t)";
            break;
        default:
            if (byte < 0x20u) {
                out += R"(\u00)";
                out.push_back(kHex[(byte >> 4u) & 0x0fu]);
                out.push_back(kHex[byte & 0x0fu]);
            } else {
                out.push_back(c);
            }
            break;
        }
    }
    out.push_back('"');
}

void append_indent(std::string& out, std::size_t indent) {
    out.append(indent * 2, ' ');
}

void serialize_into(std::string& out, const JsonValue& value, bool pretty, std::size_t indent) {
    if (value.is_null()) {
        out += "null";
        return;
    }
    if (const auto* b = value.as_bool()) {
        out += (*b ? "true" : "false");
        return;
    }
    if (const auto* i = value.as_int()) {
        out += std::to_string(*i);
        return;
    }
    if (const auto* d = value.as_double()) {
        if (!std::isfinite(*d)) {
            out += "null";
            return;
        }
        std::array<char, 64> buf{};
        const auto res = std::to_chars(buf.data(), buf.data() + buf.size(), *d);
        if (res.ec != std::errc{}) {
            out += "null";
            return;
        }
        const std::string_view sv(buf.data(), static_cast<std::size_t>(res.ptr - buf.data()));
        out.append(sv);
        if (sv.find('.') == std::string_view::npos && sv.find('e') == std::string_view::npos &&
            sv.find('E') == std::string_view::npos) {
            out += ".0";
        }
        return;
    }
    if (const auto* s = value.as_string()) {
        append_escaped_string(out, *s);
        return;
    }
    if (const auto* arr = value.as_array()) {
        if (arr->empty()) {
            out += "[]";
            return;
        }
        out.push_back('[');
        if (pretty) {
            out.push_back('\n');
        }
        for (std::size_t idx = 0; idx < arr->size(); ++idx) {
            if (idx > 0) {
                out.push_back(',');
                if (pretty) {
                    out.push_back('\n');
                }
            }
            if (pretty) {
                append_indent(out, indent + 1);
            }
            serialize_into(out, (*arr)[idx], pretty, indent + 1);
        }
        if (pretty) {
            out.push_back('\n');
            append_indent(out, indent);
        }
        out.push_back(']');
        return;
    }
    if (const auto* obj = value.as_object()) {
        if (obj->empty()) {
            out += "{}";
            return;
        }
        out.push_back('{');
        if (pretty) {
            out.push_back('\n');
        }
        bool first = true;
        for (const auto& [k, v] : *obj) {
            if (!first) {
                out.push_back(',');
                if (pretty) {
                    out.push_back('\n');
                }
            }
            first = false;
            if (pretty) {
                append_indent(out, indent + 1);
            }
            append_escaped_string(out, k);
            out.push_back(':');
            if (pretty) {
                out.push_back(' ');
            }
            serialize_into(out, v, pretty, indent + 1);
        }
        if (pretty) {
            out.push_back('\n');
            append_indent(out, indent);
        }
        out.push_back('}');
    }
}

} // namespace

std::expected<JsonValue, std::string> parse_json(std::string_view input) {
    Parser parser(input);
    return parser.parse_root();
}

std::string serialize_json(const JsonValue& value, bool pretty) {
    std::string out;
    serialize_into(out, value, pretty, 0);
    return out;
}

} // namespace argo::json
