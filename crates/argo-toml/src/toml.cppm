export module argo.toml;

import std;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.toml`)
// Practical TOML 1.0 parser + comment-preserving line-span editor
// (pure ISO C++23, zero third-party dependencies).
// ---------------------------------------------------------------------------

export namespace argo::toml {

using Scalar = std::variant<std::string, std::int64_t, double, bool>;

struct Value;

// General TOML array (may hold heterogeneous or nested values).
using Array = std::vector<Value>;

// String array such as `["-Wall", "-Wextra"]`.
using StringArray = std::vector<std::string>;

// TOML table (`std::less<>` allows transparent `std::string_view` lookup
// without allocating a temporary `std::string`).
using Table = std::map<std::string, Value, std::less<>>;

// Inline table alias kept for full source compatibility with callers expecting
// `std::get_if<argo::toml::InlineTable>(&val)`.
using InlineTable = Table;

// Array of tables such as `[[package]]`, `[[bin]]`, `[[example]]`, `[[bench]]`.
using TableArray = std::vector<Table>;

using ValueVariant =
    std::variant<std::string, std::int64_t, double, bool, Array, Table, TableArray>;

struct Value : ValueVariant {
    using ValueVariant::ValueVariant;
    using ValueVariant::operator=;

    Value() = default;
    Value(const Array& arr);
    Value(Array&& arr);
    Value(const StringArray& arr);
    Value(StringArray&& arr);

    Value& operator=(const Array& arr);
    Value& operator=(Array&& arr);

    // Populated whenever this Value holds an `Array` whose elements are all strings
    // (including an empty array `[]`), allowing both `get_array` and `get_string_array`
    // to return valid pointers into the owning Document.
    std::optional<StringArray> string_array_view;

    [[nodiscard]] std::optional<std::string_view> as_string() const noexcept;
    [[nodiscard]] std::optional<std::int64_t> as_int() const noexcept;
    [[nodiscard]] std::optional<double> as_double() const noexcept;
    [[nodiscard]] std::optional<bool> as_bool() const noexcept;
    [[nodiscard]] const Array* as_array() const noexcept;
    [[nodiscard]] const StringArray* as_string_array() const noexcept;
    [[nodiscard]] const Table* as_table() const noexcept;
    [[nodiscard]] const TableArray* as_table_array() const noexcept;

    void refresh_string_array_view();

    [[nodiscard]] bool operator==(const Value& other) const noexcept;
};

struct Document {
    // Hierarchical TOML 1.0 root table containing all keys, nested tables,
    // and arrays of tables.
    Table root;

    // Backward-compatible flat map from dotted section name ("" for root,
    // "package" for [package], "profile.dev" for [profile.dev]) to its table.
    std::map<std::string, Table, std::less<>> tables;

    [[nodiscard]] const Table* get_table(std::string_view table_name) const noexcept;
    [[nodiscard]] const Value* get_value(std::string_view table_name,
                                         std::string_view key) const noexcept;
    [[nodiscard]] std::optional<std::string_view> get_string(std::string_view table_name,
                                                             std::string_view key) const noexcept;
    [[nodiscard]] std::optional<std::int64_t> get_int(std::string_view table_name,
                                                      std::string_view key) const noexcept;
    [[nodiscard]] std::optional<double> get_double(std::string_view table_name,
                                                   std::string_view key) const noexcept;
    [[nodiscard]] std::optional<bool> get_bool(std::string_view table_name,
                                               std::string_view key) const noexcept;
    [[nodiscard]] const StringArray* get_string_array(std::string_view table_name,
                                                      std::string_view key) const noexcept;
    [[nodiscard]] const Array* get_array(std::string_view table_name,
                                         std::string_view key) const noexcept;
    [[nodiscard]] const InlineTable* get_inline_table(std::string_view table_name,
                                                      std::string_view key) const noexcept;
    [[nodiscard]] const TableArray* get_table_array(std::string_view name) const noexcept;
    [[nodiscard]] const TableArray* get_table_array(std::string_view table_name,
                                                    std::string_view key) const noexcept;
};

// Parses practical TOML 1.0 text into a `Document`.
// On syntax/semantic errors, returns an error message prefixed with `line N: ...`.
[[nodiscard]] std::expected<Document, std::string> parse(std::string_view input);

// Comment-preserving line-span editor for `Argo.toml` and similar manifests.
// Preserves unrelated comments, blank lines, line endings, and trailing inline
// comments while tracking multiline strings and multiline arrays accurately.
class Editor {
  public:
    // Parses and validates raw TOML text into a comment-preserving editor.
    [[nodiscard]] static std::expected<Editor, std::string> parse(std::string_view input);

    // Updates `key` inside `[section]` (or root when `section` is empty) in place,
    // inserts it at the end of `[section]` if absent, or appends a new `[section]`
    // block at EOF if the section does not yet exist.
    void set_entry(std::string_view section, std::string_view key,
                   std::string_view formatted_value);

    // Removes `key` (including all lines of a multiline array/string value) from
    // `[section]` (or root when `section` is empty). Returns true iff found and removed.
    [[nodiscard]] bool remove_entry(std::string_view section, std::string_view key);

    // Renders the edited TOML text with original line endings preserved.
    [[nodiscard]] std::string render() const;

    // Re-parses `render()` through `argo::toml::parse` as a defense-in-depth guard.
    [[nodiscard]] std::expected<Document, std::string> validate() const;

  private:
    struct KeySpan {
        std::string normalized_key;
        std::string raw_key;
        std::string indent;
        std::string trailing_comment;
        std::size_t start_line = 0;
        std::size_t end_line = 0;
    };

    struct SectionSpan {
        std::string name;
        std::vector<std::string> path_segments;
        bool is_root = false;
        std::size_t header_line = 0; // meaningful when !is_root
        std::size_t end_line = 0;    // inclusive index of last line belonging to section
        bool has_lines = false;
        std::vector<KeySpan> keys;
    };

    Editor() = default;
    void reindex();

    std::vector<std::string> lines_;
    std::string line_ending_ = "\n";
    bool trailing_newline_ = false;
    std::vector<SectionSpan> sections_;
};

} // namespace argo::toml

// ---------------------------------------------------------------------------
// Value, Document, Parser, and Editor implementations
// ---------------------------------------------------------------------------

namespace argo::toml {

// --- Value methods ---

Value::Value(const Array& arr) : ValueVariant(arr) {
    refresh_string_array_view();
}

Value::Value(Array&& arr) : ValueVariant(std::move(arr)) {
    refresh_string_array_view();
}

Value::Value(const StringArray& arr) : ValueVariant(Array{}) {
    auto& out = std::get<Array>(*this);
    out.reserve(arr.size());
    for (const auto& s : arr) {
        out.emplace_back(s);
    }
    string_array_view = arr;
}

Value::Value(StringArray&& arr) : ValueVariant(Array{}) {
    auto& out = std::get<Array>(*this);
    out.reserve(arr.size());
    for (const auto& s : arr) {
        out.emplace_back(s);
    }
    string_array_view = std::move(arr);
}

Value& Value::operator=(const Array& arr) {
    ValueVariant::operator=(arr);
    refresh_string_array_view();
    return *this;
}

Value& Value::operator=(Array&& arr) {
    ValueVariant::operator=(std::move(arr));
    refresh_string_array_view();
    return *this;
}

void Value::refresh_string_array_view() {
    const auto* arr = std::get_if<Array>(this);
    if (arr == nullptr) {
        string_array_view.reset();
        return;
    }
    StringArray strings;
    strings.reserve(arr->size());
    for (const auto& elem : *arr) {
        const auto* s = std::get_if<std::string>(&elem);
        if (s == nullptr) {
            string_array_view.reset();
            return;
        }
        strings.push_back(*s);
    }
    string_array_view = std::move(strings);
}

std::optional<std::string_view> Value::as_string() const noexcept {
    if (const auto* s = std::get_if<std::string>(this)) {
        return std::string_view{*s};
    }
    return std::nullopt;
}

std::optional<std::int64_t> Value::as_int() const noexcept {
    if (const auto* n = std::get_if<std::int64_t>(this)) {
        return *n;
    }
    return std::nullopt;
}

std::optional<double> Value::as_double() const noexcept {
    if (const auto* d = std::get_if<double>(this)) {
        return *d;
    }
    return std::nullopt;
}

std::optional<bool> Value::as_bool() const noexcept {
    if (const auto* b = std::get_if<bool>(this)) {
        return *b;
    }
    return std::nullopt;
}

const Array* Value::as_array() const noexcept {
    return std::get_if<Array>(this);
}

const StringArray* Value::as_string_array() const noexcept {
    if (!std::holds_alternative<Array>(*this) || !string_array_view.has_value()) {
        return nullptr;
    }
    return &*string_array_view;
}

const Table* Value::as_table() const noexcept {
    return std::get_if<Table>(this);
}

const TableArray* Value::as_table_array() const noexcept {
    return std::get_if<TableArray>(this);
}

bool Value::operator==(const Value& other) const noexcept {
    return static_cast<const ValueVariant&>(*this) == static_cast<const ValueVariant&>(other);
}

// --- Document methods ---

namespace {
[[nodiscard]] std::optional<std::vector<std::string>>
parse_dotted_key_segments(std::string_view text, std::size_t& pos);
} // namespace

const Table* Document::get_table(std::string_view table_name) const noexcept {
    if (const auto it = tables.find(table_name); it != tables.end()) {
        return &it->second;
    }
    if (table_name.empty()) {
        return nullptr;
    }
    try {
        std::size_t pos = 0;
        const auto segs = parse_dotted_key_segments(table_name, pos);
        if (!segs || segs->empty() || pos != table_name.size()) {
            return nullptr;
        }
        const Table* cur = &root;
        for (const auto& seg : *segs) {
            const auto it = cur->find(seg);
            if (it == cur->end()) {
                return nullptr;
            }
            cur = it->second.as_table();
            if (cur == nullptr) {
                return nullptr;
            }
        }
        return cur;
    } catch (...) {
        return nullptr;
    }
}

const Value* Document::get_value(std::string_view table_name, std::string_view key) const noexcept {
    const Table* tbl = get_table(table_name);
    if (tbl == nullptr) {
        return nullptr;
    }
    const auto it = tbl->find(key);
    if (it == tbl->end()) {
        return nullptr;
    }
    return &it->second;
}

std::optional<std::string_view> Document::get_string(std::string_view table_name,
                                                     std::string_view key) const noexcept {
    const Value* val = get_value(table_name, key);
    return val != nullptr ? val->as_string() : std::nullopt;
}

std::optional<std::int64_t> Document::get_int(std::string_view table_name,
                                              std::string_view key) const noexcept {
    const Value* val = get_value(table_name, key);
    return val != nullptr ? val->as_int() : std::nullopt;
}

std::optional<double> Document::get_double(std::string_view table_name,
                                           std::string_view key) const noexcept {
    const Value* val = get_value(table_name, key);
    return val != nullptr ? val->as_double() : std::nullopt;
}

std::optional<bool> Document::get_bool(std::string_view table_name,
                                       std::string_view key) const noexcept {
    const Value* val = get_value(table_name, key);
    return val != nullptr ? val->as_bool() : std::nullopt;
}

const StringArray* Document::get_string_array(std::string_view table_name,
                                              std::string_view key) const noexcept {
    const Value* val = get_value(table_name, key);
    return val != nullptr ? val->as_string_array() : nullptr;
}

const Array* Document::get_array(std::string_view table_name, std::string_view key) const noexcept {
    const Value* val = get_value(table_name, key);
    return val != nullptr ? val->as_array() : nullptr;
}

const InlineTable* Document::get_inline_table(std::string_view table_name,
                                              std::string_view key) const noexcept {
    const Value* val = get_value(table_name, key);
    return val != nullptr ? val->as_table() : nullptr;
}

const TableArray* Document::get_table_array(std::string_view name) const noexcept {
    if (name.empty()) {
        return nullptr;
    }
    if (const auto direct = root.find(name); direct != root.end()) {
        if (const auto* arr = direct->second.as_table_array()) {
            return arr;
        }
    }
    try {
        std::size_t pos = 0;
        if (const auto segs = parse_dotted_key_segments(name, pos);
            segs && !segs->empty() && pos == name.size()) {
            const Table* cur = &root;
            for (std::size_t i = 0; i < segs->size(); ++i) {
                const auto it = cur->find((*segs)[i]);
                if (it == cur->end()) {
                    return nullptr;
                }
                if (i + 1 == segs->size()) {
                    return it->second.as_table_array();
                }
                cur = it->second.as_table();
                if (cur == nullptr) {
                    return nullptr;
                }
            }
        }
    } catch (...) {
        return nullptr;
    }
    const Table* cur = &root;
    std::size_t start = 0;
    while (true) {
        const auto dot = name.find('.', start);
        const bool is_last = (dot == std::string_view::npos);
        const auto seg = is_last ? name.substr(start) : name.substr(start, dot - start);
        const auto it = cur->find(seg);
        if (it == cur->end()) {
            return nullptr;
        }
        if (is_last) {
            return it->second.as_table_array();
        }
        cur = it->second.as_table();
        if (cur == nullptr) {
            return nullptr;
        }
        start = dot + 1;
    }
}

const TableArray* Document::get_table_array(std::string_view table_name,
                                            std::string_view key) const noexcept {
    const Value* val = get_value(table_name, key);
    return val != nullptr ? val->as_table_array() : nullptr;
}

// ---------------------------------------------------------------------------
// Module-private character, Unicode, and table helpers
// ---------------------------------------------------------------------------

namespace {

constexpr std::size_t kMaxNestingDepth = 128;
constexpr std::string_view kUtf8Bom = "\xEF\xBB\xBF";

[[nodiscard]] std::string_view strip_utf8_bom(std::string_view input) noexcept {
    if (input.starts_with(kUtf8Bom)) {
        input.remove_prefix(kUtf8Bom.size());
    }
    return input;
}

[[nodiscard]] bool is_bare_key_char(char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
           c == '-';
}

[[nodiscard]] bool is_valid_bare_key(std::string_view key) noexcept {
    return !key.empty() && std::ranges::all_of(key, is_bare_key_char);
}

[[nodiscard]] bool is_ascii_digit(char c) noexcept {
    return c >= '0' && c <= '9';
}

[[nodiscard]] bool is_hex_digit(char c) noexcept {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

[[nodiscard]] std::uint32_t hex_value(char c) noexcept {
    if (c >= '0' && c <= '9') {
        return static_cast<std::uint32_t>(c - '0');
    }
    if (c >= 'a' && c <= 'f') {
        return static_cast<std::uint32_t>(10 + (c - 'a'));
    }
    return static_cast<std::uint32_t>(10 + (c - 'A'));
}

[[nodiscard]] bool is_disallowed_control_char(char c) noexcept {
    const auto uc = static_cast<unsigned char>(c);
    return (uc < 0x20u && uc != 0x09u) || uc == 0x7Fu;
}

[[nodiscard]] std::string_view trim_horiz(std::string_view s) noexcept {
    constexpr std::string_view kWs = " \t\r";
    const auto first = s.find_first_not_of(kWs);
    if (first == std::string_view::npos) {
        return {};
    }
    const auto last = s.find_last_not_of(kWs);
    return s.substr(first, last - first + 1);
}

// Encodes a validated Unicode scalar value into UTF-8 bytes appended to `out`.
[[nodiscard]] bool append_utf8(std::string& out, std::uint32_t cp) {
    if (cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) {
        return false;
    }
    if (cp <= 0x7Fu) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFu) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6u)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFFu) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12u)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6u) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18u)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12u) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6u) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
    return true;
}

[[nodiscard]] std::string join_key_path(const std::vector<std::string>& path) {
    std::string joined;
    for (std::size_t i = 0; i < path.size(); ++i) {
        if (i > 0) {
            joined.push_back('.');
        }
        joined += path[i];
    }
    return joined;
}

// Populates the backward-compatible flat `Document::tables` view from `Document::root`.
void populate_flat_tables_rec(const Table& tbl, const std::string& prefix,
                              std::map<std::string, Table, std::less<>>& out,
                              std::size_t depth = 0) {
    if (depth >= kMaxNestingDepth) {
        return;
    }
    for (const auto& [k, v] : tbl) {
        if (const auto* child = v.as_table()) {
            const std::string path = prefix.empty() ? k : (prefix + "." + k);
            out.try_emplace(path, *child);
            populate_flat_tables_rec(*child, path, out, depth + 1);
        }
    }
}

void populate_flat_tables(Document& doc) {
    doc.tables.clear();
    if (!doc.root.empty()) {
        doc.tables.emplace(std::string{}, doc.root);
    }
    populate_flat_tables_rec(doc.root, "", doc.tables);
}

// ---------------------------------------------------------------------------
// Recursive-descent practical TOML 1.0 parser
// ---------------------------------------------------------------------------

enum class TableOrigin {
    Implicit,      // Created as super-table by `[a.b]`
    ExplicitTable, // Opened explicitly by `[a.b]`
    InlineTable,   // Created by `{ ... }` (closed to extension)
    DottedTable,   // Created by dotted key `a.b = 1`
};

struct MetaNode {
    TableOrigin origin = TableOrigin::Implicit;
    bool defined_by_header = false;
    bool is_table_array = false;
    std::map<std::string, MetaNode, std::less<>> children;
    std::vector<MetaNode> array_elements;
};

class Parser {
  public:
    explicit Parser(std::string_view src) noexcept : src_(src) {}

    [[nodiscard]] std::expected<Document, std::string> parse_document() {
        Document doc;
        MetaNode root_meta;
        root_meta.origin = TableOrigin::ExplicitTable;
        root_meta.defined_by_header = true;

        Table* current_table = &doc.root;
        MetaNode* current_meta = &root_meta;

        while (!eof()) {
            skip_ws_newlines_and_comments();
            if (eof()) {
                break;
            }

            if (peek() == '[') {
                if (peek(1) == '[') {
                    auto res = parse_array_of_tables_header(doc.root, root_meta);
                    if (!res) {
                        return std::unexpected(res.error());
                    }
                    current_table = res->first;
                    current_meta = res->second;
                } else {
                    auto res = parse_table_header(doc.root, root_meta);
                    if (!res) {
                        return std::unexpected(res.error());
                    }
                    current_table = res->first;
                    current_meta = res->second;
                }
                if (auto tail = expect_line_end(); !tail) {
                    return std::unexpected(tail.error());
                }
                continue;
            }

            if (auto kv = parse_key_value(*current_table, *current_meta, 0); !kv) {
                return std::unexpected(kv.error());
            }
            if (auto tail = expect_line_end(); !tail) {
                return std::unexpected(tail.error());
            }
        }

        populate_flat_tables(doc);
        return doc;
    }

  private:
    [[nodiscard]] bool eof() const noexcept {
        return pos_ >= src_.size();
    }

    [[nodiscard]] char peek(std::size_t offset = 0) const noexcept {
        if (pos_ + offset >= src_.size()) {
            return '\0';
        }
        return src_[pos_ + offset];
    }

    char advance() noexcept {
        const char c = src_[pos_++];
        if (c == '\n') {
            ++line_;
        }
        return c;
    }

    void skip_horiz_ws() noexcept {
        while (!eof() && (peek() == ' ' || peek() == '\t')) {
            ++pos_;
        }
    }

    void skip_comment_to_eol() noexcept {
        if (!eof() && peek() == '#') {
            while (!eof() && peek() != '\n') {
                ++pos_;
            }
        }
    }

    void skip_ws_newlines_and_comments() noexcept {
        while (!eof()) {
            const char c = peek();
            if (c == ' ' || c == '\t' || c == '\r') {
                ++pos_;
            } else if (c == '\n') {
                advance();
            } else if (c == '#') {
                skip_comment_to_eol();
            } else {
                break;
            }
        }
    }

    [[nodiscard]] std::expected<void, std::string> expect_line_end() {
        skip_horiz_ws();
        skip_comment_to_eol();
        if (eof()) {
            return {};
        }
        if (peek() == '\r' && peek(1) == '\n') {
            pos_ += 2;
            ++line_;
            return {};
        }
        if (peek() == '\n') {
            advance();
            return {};
        }
        return std::unexpected(std::format("line {}: unexpected trailing characters", line_));
    }

    // --- Escape & String Parsing ---

    [[nodiscard]] std::expected<void, std::string> parse_escape(std::string& out,
                                                                std::size_t err_line) {
        if (eof()) {
            return std::unexpected(std::format("line {}: unterminated escape", err_line));
        }
        const char esc = advance();
        switch (esc) {
        case 'b':
            out.push_back('\b');
            return {};
        case 't':
            out.push_back('\t');
            return {};
        case 'n':
            out.push_back('\n');
            return {};
        case 'f':
            out.push_back('\f');
            return {};
        case 'r':
            out.push_back('\r');
            return {};
        case '"':
            out.push_back('"');
            return {};
        case '\\':
            out.push_back('\\');
            return {};
        case 'u':
        case 'U': {
            const std::size_t count = (esc == 'u') ? 4u : 8u;
            std::uint32_t cp = 0;
            for (std::size_t i = 0; i < count; ++i) {
                if (eof() || !is_hex_digit(peek())) {
                    return std::unexpected(
                        std::format("line {}: invalid unicode escape '\\{}'", err_line, esc));
                }
                cp = (cp << 4u) | hex_value(advance());
            }
            if (!append_utf8(out, cp)) {
                return std::unexpected(
                    std::format("line {}: invalid unicode scalar value U+{:04X}", err_line, cp));
            }
            return {};
        }
        default:
            return std::unexpected(
                std::format("line {}: unsupported escape '\\{}'", err_line, esc));
        }
    }

    [[nodiscard]] std::expected<std::string, std::string> parse_basic_string() {
        const std::size_t start_line = line_;
        advance(); // consume opening '"'
        std::string out;
        while (!eof()) {
            const char c = peek();
            if (c == '"') {
                advance();
                return out;
            }
            if (c == '\n' || c == '\r') {
                return std::unexpected(
                    std::format("line {}: unterminated string literal", start_line));
            }
            if (c == '\\') {
                advance();
                if (auto res = parse_escape(out, start_line); !res) {
                    return std::unexpected(res.error());
                }
                continue;
            }
            if (is_disallowed_control_char(c)) {
                return std::unexpected(
                    std::format("line {}: unescaped control character in string", start_line));
            }
            out.push_back(advance());
        }
        return std::unexpected(std::format("line {}: unterminated string literal", start_line));
    }

    [[nodiscard]] std::expected<std::string, std::string> parse_multiline_basic_string() {
        const std::size_t start_line = line_;
        pos_ += 3; // consume opening """
        // Trim a single immediate newline following the opening delimiter.
        if (peek() == '\r' && peek(1) == '\n') {
            pos_ += 2;
            ++line_;
        } else if (peek() == '\n') {
            advance();
        }

        std::string out;
        while (!eof()) {
            const char c = peek();
            if (c == '"' && peek(1) == '"' && peek(2) == '"') {
                std::size_t qcount = 0;
                while (peek(qcount) == '"') {
                    ++qcount;
                }
                if (qcount > 5) {
                    return std::unexpected(std::format(
                        "line {}: too many consecutive quotes in multiline basic string", line_));
                }
                for (std::size_t i = 0; i < qcount - 3; ++i) {
                    out.push_back('"');
                }
                pos_ += qcount;
                return out;
            }
            if (c == '\\') {
                // Check for line-ending backslash: `\` + [spaces/tabs]* + newline.
                std::size_t look = 1;
                while (peek(look) == ' ' || peek(look) == '\t') {
                    ++look;
                }
                if (peek(look) == '\n' || (peek(look) == '\r' && peek(look + 1) == '\n')) {
                    pos_ += look;
                    // Consume the newline and all following whitespace/newlines.
                    while (!eof()) {
                        const char w = peek();
                        if (w == ' ' || w == '\t' || w == '\r') {
                            ++pos_;
                        } else if (w == '\n') {
                            advance();
                        } else {
                            break;
                        }
                    }
                    continue;
                }
                const std::size_t esc_line = line_;
                advance(); // consume '\'
                if (auto res = parse_escape(out, esc_line); !res) {
                    return std::unexpected(res.error());
                }
                continue;
            }
            if (c == '\r' && peek(1) == '\n') {
                pos_ += 2;
                ++line_;
                out.push_back('\n');
                continue;
            }
            if (c == '\n') {
                out.push_back(advance());
                continue;
            }
            if (is_disallowed_control_char(c)) {
                return std::unexpected(
                    std::format("line {}: unescaped control character in multiline string", line_));
            }
            out.push_back(advance());
        }
        return std::unexpected(
            std::format("line {}: unterminated multiline basic string", start_line));
    }

    [[nodiscard]] std::expected<std::string, std::string> parse_literal_string() {
        const std::size_t start_line = line_;
        advance(); // consume opening '\''
        std::string out;
        while (!eof()) {
            const char c = peek();
            if (c == '\'') {
                advance();
                return out;
            }
            if (c == '\n' || c == '\r') {
                return std::unexpected(
                    std::format("line {}: unterminated literal string", start_line));
            }
            if (is_disallowed_control_char(c)) {
                return std::unexpected(std::format(
                    "line {}: unescaped control character in literal string", start_line));
            }
            out.push_back(advance());
        }
        return std::unexpected(std::format("line {}: unterminated literal string", start_line));
    }

    [[nodiscard]] std::expected<std::string, std::string> parse_multiline_literal_string() {
        const std::size_t start_line = line_;
        pos_ += 3; // consume opening '''
        if (peek() == '\r' && peek(1) == '\n') {
            pos_ += 2;
            ++line_;
        } else if (peek() == '\n') {
            advance();
        }

        std::string out;
        while (!eof()) {
            const char c = peek();
            if (c == '\'' && peek(1) == '\'' && peek(2) == '\'') {
                std::size_t qcount = 0;
                while (peek(qcount) == '\'') {
                    ++qcount;
                }
                if (qcount > 5) {
                    return std::unexpected(std::format(
                        "line {}: too many consecutive quotes in multiline literal string", line_));
                }
                for (std::size_t i = 0; i < qcount - 3; ++i) {
                    out.push_back('\'');
                }
                pos_ += qcount;
                return out;
            }
            if (c == '\r' && peek(1) == '\n') {
                pos_ += 2;
                ++line_;
                out.push_back('\n');
                continue;
            }
            if (c == '\n') {
                out.push_back(advance());
                continue;
            }
            if (is_disallowed_control_char(c)) {
                return std::unexpected(std::format(
                    "line {}: unescaped control character in multiline literal string", line_));
            }
            out.push_back(advance());
        }
        return std::unexpected(
            std::format("line {}: unterminated multiline literal string", start_line));
    }

    // --- Key & Key Path Parsing ---

    [[nodiscard]] std::expected<std::string, std::string> parse_key_segment() {
        if (eof()) {
            return std::unexpected(std::format("line {}: expected key", line_));
        }
        const char c = peek();
        if (c == '"') {
            if (peek(1) == '"' && peek(2) == '"') {
                return std::unexpected(
                    std::format("line {}: multiline string is not a valid key", line_));
            }
            return parse_basic_string();
        }
        if (c == '\'') {
            if (peek(1) == '\'' && peek(2) == '\'') {
                return std::unexpected(
                    std::format("line {}: multiline literal string is not a valid key", line_));
            }
            return parse_literal_string();
        }
        const std::size_t start = pos_;
        while (!eof() && is_bare_key_char(peek())) {
            ++pos_;
        }
        if (pos_ == start) {
            return std::unexpected(std::format("line {}: invalid key", line_));
        }
        return std::string(src_.substr(start, pos_ - start));
    }

    [[nodiscard]] std::expected<std::vector<std::string>, std::string> parse_key_path() {
        std::vector<std::string> segments;
        auto first = parse_key_segment();
        if (!first) {
            return std::unexpected(first.error());
        }
        segments.push_back(std::move(*first));

        while (true) {
            skip_horiz_ws();
            if (eof() || peek() != '.') {
                break;
            }
            if (segments.size() >= kMaxNestingDepth) {
                return std::unexpected(
                    std::format("line {}: maximum key path depth exceeded", line_));
            }
            advance(); // consume '.'
            skip_horiz_ws();
            auto seg = parse_key_segment();
            if (!seg) {
                return std::unexpected(seg.error());
            }
            segments.push_back(std::move(*seg));
        }
        return segments;
    }

    // --- Number / Boolean Parsing ---

    [[nodiscard]] std::expected<Value, std::string>
    parse_prefixed_int(std::string_view token, int base, std::size_t err_line) {
        const auto body = token.substr(2);
        if (body.empty()) {
            return std::unexpected(std::format("line {}: invalid integer '{}'", err_line, token));
        }

        auto is_valid_digit = [base](char c) noexcept -> bool {
            if (base == 16) {
                return is_hex_digit(c);
            }
            if (base == 8) {
                return c >= '0' && c <= '7';
            }
            return c == '0' || c == '1';
        };

        std::string digits;
        digits.reserve(body.size());
        bool prev_underscore = true; // disallows leading '_'
        for (std::size_t i = 0; i < body.size(); ++i) {
            const char c = body[i];
            if (c == '_') {
                if (prev_underscore || i + 1 == body.size()) {
                    return std::unexpected(std::format(
                        "line {}: invalid underscore in integer '{}'", err_line, token));
                }
                prev_underscore = true;
            } else if (is_valid_digit(c)) {
                digits.push_back(c);
                prev_underscore = false;
            } else {
                return std::unexpected(
                    std::format("line {}: invalid integer '{}'", err_line, token));
            }
        }

        std::uint64_t uval = 0;
        const auto [ptr, ec] =
            std::from_chars(digits.data(), digits.data() + digits.size(), uval, base);
        if (ec != std::errc{} || ptr != digits.data() + digits.size() ||
            uval > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
            return std::unexpected(
                std::format("line {}: integer out of range '{}'", err_line, token));
        }
        return Value{static_cast<std::int64_t>(uval)};
    }

    [[nodiscard]] std::expected<Value, std::string> parse_decimal_int(std::string_view token,
                                                                      std::size_t err_line) {
        std::size_t idx = 0;
        bool negative = false;
        if (token[idx] == '+' || token[idx] == '-') {
            negative = (token[idx] == '-');
            ++idx;
        }
        if (idx >= token.size()) {
            return std::unexpected(std::format("line {}: invalid integer '{}'", err_line, token));
        }

        const auto body = token.substr(idx);
        // Leading zero is forbidden in multi-character decimal integers (e.g. `01`, `0_1`).
        if (body[0] == '0' && body.size() > 1) {
            return std::unexpected(
                std::format("line {}: leading zero not allowed in integer '{}'", err_line, token));
        }

        std::string clean;
        clean.reserve(body.size() + 1);
        if (negative) {
            clean.push_back('-');
        }
        bool prev_underscore = true;
        for (std::size_t i = 0; i < body.size(); ++i) {
            const char c = body[i];
            if (c == '_') {
                if (prev_underscore || i + 1 == body.size()) {
                    return std::unexpected(std::format(
                        "line {}: invalid underscore in integer '{}'", err_line, token));
                }
                prev_underscore = true;
            } else if (is_ascii_digit(c)) {
                clean.push_back(c);
                prev_underscore = false;
            } else {
                return std::unexpected(std::format("line {}: invalid value '{}'", err_line, token));
            }
        }

        std::int64_t num = 0;
        const auto [ptr, ec] = std::from_chars(clean.data(), clean.data() + clean.size(), num);
        if (ec != std::errc{} || ptr != clean.data() + clean.size()) {
            return std::unexpected(
                std::format("line {}: integer out of range '{}'", err_line, token));
        }
        return Value{num};
    }

    [[nodiscard]] std::expected<Value, std::string> parse_float(std::string_view token,
                                                                std::size_t err_line) {
        std::size_t idx = 0;
        std::string clean;
        clean.reserve(token.size());
        if (token[idx] == '+') {
            ++idx; // std::from_chars rejects leading '+'
        } else if (token[idx] == '-') {
            clean.push_back('-');
            ++idx;
        }
        if (idx >= token.size()) {
            return std::unexpected(std::format("line {}: invalid float '{}'", err_line, token));
        }

        // Parse integer part (required; no multi-digit leading zero).
        const std::size_t int_start = idx;
        if (!is_ascii_digit(token[idx])) {
            return std::unexpected(std::format("line {}: invalid float '{}'", err_line, token));
        }
        bool prev_underscore = false;
        while (idx < token.size() && (is_ascii_digit(token[idx]) || token[idx] == '_')) {
            if (token[idx] == '_') {
                if (prev_underscore || idx + 1 >= token.size() || !is_ascii_digit(token[idx + 1])) {
                    return std::unexpected(
                        std::format("line {}: invalid underscore in float '{}'", err_line, token));
                }
                prev_underscore = true;
            } else {
                clean.push_back(token[idx]);
                prev_underscore = false;
            }
            ++idx;
        }
        if (token[int_start] == '0' && (idx - int_start) > 1) {
            return std::unexpected(
                std::format("line {}: leading zero not allowed in float '{}'", err_line, token));
        }

        bool seen_dot = false;
        bool seen_exp = false;

        // Optional fractional part: `.` followed by at least one digit.
        if (idx < token.size() && token[idx] == '.') {
            seen_dot = true;
            clean.push_back('.');
            ++idx;
            if (idx >= token.size() || !is_ascii_digit(token[idx])) {
                return std::unexpected(std::format("line {}: invalid float '{}'", err_line, token));
            }
            prev_underscore = false;
            while (idx < token.size() && (is_ascii_digit(token[idx]) || token[idx] == '_')) {
                if (token[idx] == '_') {
                    if (prev_underscore || idx + 1 >= token.size() ||
                        !is_ascii_digit(token[idx + 1])) {
                        return std::unexpected(std::format(
                            "line {}: invalid underscore in float '{}'", err_line, token));
                    }
                    prev_underscore = true;
                } else {
                    clean.push_back(token[idx]);
                    prev_underscore = false;
                }
                ++idx;
            }
        }

        // Optional exponent part: (`e`|`E`) [`+`|`-`] digits.
        if (idx < token.size() && (token[idx] == 'e' || token[idx] == 'E')) {
            seen_exp = true;
            clean.push_back('e');
            ++idx;
            if (idx < token.size() && (token[idx] == '+' || token[idx] == '-')) {
                clean.push_back(token[idx]);
                ++idx;
            }
            if (idx >= token.size() || !is_ascii_digit(token[idx])) {
                return std::unexpected(
                    std::format("line {}: invalid float exponent '{}'", err_line, token));
            }
            prev_underscore = false;
            while (idx < token.size() && (is_ascii_digit(token[idx]) || token[idx] == '_')) {
                if (token[idx] == '_') {
                    if (prev_underscore || idx + 1 >= token.size() ||
                        !is_ascii_digit(token[idx + 1])) {
                        return std::unexpected(std::format(
                            "line {}: invalid underscore in float '{}'", err_line, token));
                    }
                    prev_underscore = true;
                } else {
                    clean.push_back(token[idx]);
                    prev_underscore = false;
                }
                ++idx;
            }
        }

        if ((!seen_dot && !seen_exp) || idx != token.size()) {
            return std::unexpected(std::format("line {}: invalid float '{}'", err_line, token));
        }

        double val = 0.0;
        const auto [ptr, ec] = std::from_chars(clean.data(), clean.data() + clean.size(), val);
        if (ec != std::errc{} || ptr != clean.data() + clean.size()) {
            return std::unexpected(
                std::format("line {}: float out of range '{}'", err_line, token));
        }
        return Value{val};
    }

    [[nodiscard]] std::expected<Value, std::string> parse_bare_scalar() {
        const std::size_t err_line = line_;
        const std::size_t start = pos_;
        while (!eof()) {
            const char c = peek();
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '#' || c == ',' ||
                c == ']' || c == '}') {
                break;
            }
            ++pos_;
        }
        const auto token = src_.substr(start, pos_ - start);
        if (token.empty()) {
            return std::unexpected(std::format("line {}: missing value", err_line));
        }

        if (token == "true") {
            return Value{true};
        }
        if (token == "false") {
            return Value{false};
        }
        if (token == "inf" || token == "+inf") {
            return Value{std::numeric_limits<double>::infinity()};
        }
        if (token == "-inf") {
            return Value{-std::numeric_limits<double>::infinity()};
        }
        if (token == "nan" || token == "+nan") {
            return Value{std::numeric_limits<double>::quiet_NaN()};
        }
        if (token == "-nan") {
            return Value{-std::numeric_limits<double>::quiet_NaN()};
        }

        if (token.size() >= 2 && token[0] == '0') {
            if (token[1] == 'x') {
                return parse_prefixed_int(token, 16, err_line);
            }
            if (token[1] == 'o') {
                return parse_prefixed_int(token, 8, err_line);
            }
            if (token[1] == 'b') {
                return parse_prefixed_int(token, 2, err_line);
            }
        }

        if (token.find('.') != std::string_view::npos ||
            token.find('e') != std::string_view::npos ||
            token.find('E') != std::string_view::npos) {
            return parse_float(token, err_line);
        }

        return parse_decimal_int(token, err_line);
    }

    // --- Array & Inline Table Parsing ---

    [[nodiscard]] std::expected<Value, std::string> parse_array(std::size_t depth) {
        if (depth >= kMaxNestingDepth) {
            return std::unexpected(std::format("line {}: maximum nesting depth exceeded", line_));
        }
        const std::size_t open_line = line_;
        advance(); // consume '['
        Array arr;

        while (true) {
            skip_ws_newlines_and_comments();
            if (eof()) {
                return std::unexpected(std::format("line {}: unclosed array", open_line));
            }
            if (peek() == ']') {
                advance();
                return Value{std::move(arr)};
            }

            auto elem = parse_value(depth + 1);
            if (!elem) {
                return std::unexpected(elem.error());
            }
            arr.push_back(std::move(*elem));

            skip_ws_newlines_and_comments();
            if (eof()) {
                return std::unexpected(std::format("line {}: unclosed array", open_line));
            }
            if (peek() == ',') {
                advance();
                continue;
            }
            if (peek() == ']') {
                advance();
                return Value{std::move(arr)};
            }
            return std::unexpected(std::format("line {}: expected ',' or ']' in array", line_));
        }
    }

    [[nodiscard]] std::expected<Value, std::string> parse_inline_table(std::size_t depth) {
        if (depth >= kMaxNestingDepth) {
            return std::unexpected(std::format("line {}: maximum nesting depth exceeded", line_));
        }
        const std::size_t open_line = line_;
        advance(); // consume '{'
        Table tbl;
        MetaNode meta;
        meta.origin = TableOrigin::InlineTable;

        skip_horiz_ws();
        if (!eof() && peek() == '}') {
            advance();
            return Value{std::move(tbl)};
        }

        while (true) {
            skip_horiz_ws();
            if (eof() || peek() == '\n' || peek() == '\r') {
                return std::unexpected(std::format("line {}: unclosed inline table", open_line));
            }
            if (peek() == '}') {
                return std::unexpected(
                    std::format("line {}: trailing comma in inline table", line_));
            }

            if (auto kv = parse_key_value(tbl, meta, depth + 1); !kv) {
                return std::unexpected(kv.error());
            }

            skip_horiz_ws();
            if (eof() || peek() == '\n' || peek() == '\r') {
                return std::unexpected(std::format("line {}: unclosed inline table", open_line));
            }
            if (peek() == ',') {
                advance();
                skip_horiz_ws();
                if (!eof() && peek() == '}') {
                    return std::unexpected(
                        std::format("line {}: trailing comma in inline table", line_));
                }
                continue;
            }
            if (peek() == '}') {
                advance();
                return Value{std::move(tbl)};
            }
            return std::unexpected(
                std::format("line {}: expected ',' or '}}' in inline table", line_));
        }
    }

    [[nodiscard]] std::expected<Value, std::string> parse_value(std::size_t depth) {
        if (eof() || peek() == '\n' || peek() == '\r' || peek() == '#') {
            return std::unexpected(std::format("line {}: missing value", line_));
        }
        const char c = peek();
        if (c == '"') {
            if (peek(1) == '"' && peek(2) == '"') {
                return parse_multiline_basic_string().transform(
                    [](std::string s) { return Value{std::move(s)}; });
            }
            return parse_basic_string().transform(
                [](std::string s) { return Value{std::move(s)}; });
        }
        if (c == '\'') {
            if (peek(1) == '\'' && peek(2) == '\'') {
                return parse_multiline_literal_string().transform(
                    [](std::string s) { return Value{std::move(s)}; });
            }
            return parse_literal_string().transform(
                [](std::string s) { return Value{std::move(s)}; });
        }
        if (c == '[') {
            return parse_array(depth);
        }
        if (c == '{') {
            return parse_inline_table(depth);
        }
        return parse_bare_scalar();
    }

    // --- Table Navigation & Key-Value Insertion ---

    [[nodiscard]] std::expected<std::pair<Table*, MetaNode*>, std::string>
    navigate_intermediate_tables(Table& root, MetaNode& root_meta,
                                 const std::vector<std::string>& path, std::size_t header_line) {
        Table* cur = &root;
        MetaNode* meta = &root_meta;

        for (std::size_t i = 0; i + 1 < path.size(); ++i) {
            const auto& seg = path[i];
            const auto it = cur->find(seg);
            if (it == cur->end()) {
                const auto inserted = cur->emplace(seg, Value{Table{}});
                auto& child_meta = meta->children[seg];
                child_meta.origin = TableOrigin::Implicit;
                cur = std::get_if<Table>(&inserted.first->second);
                meta = &child_meta;
                continue;
            }
            auto& child_meta = meta->children[seg];
            if (auto* tbl = std::get_if<Table>(&it->second)) {
                if (child_meta.origin == TableOrigin::InlineTable) {
                    return std::unexpected(
                        std::format("line {}: cannot extend inline table '{}'", header_line, seg));
                }
                cur = tbl;
                meta = &child_meta;
            } else if (auto* arr = std::get_if<TableArray>(&it->second)) {
                if (arr->empty() || child_meta.array_elements.empty()) {
                    return std::unexpected(
                        std::format("line {}: empty array of tables '{}'", header_line, seg));
                }
                cur = &arr->back();
                meta = &child_meta.array_elements.back();
            } else {
                return std::unexpected(std::format("line {}: key '{}' already defined as non-table",
                                                   header_line, seg));
            }
        }

        return std::pair{cur, meta};
    }

    [[nodiscard]] std::expected<std::pair<Table*, MetaNode*>, std::string>
    parse_table_header(Table& root, MetaNode& root_meta) {
        const std::size_t header_line = line_;
        advance(); // consume '['
        skip_horiz_ws();
        auto path = parse_key_path();
        if (!path) {
            return std::unexpected(std::format("line {}: invalid table header", header_line));
        }
        skip_horiz_ws();
        if (eof() || peek() != ']') {
            return std::unexpected(std::format("line {}: unclosed table header", header_line));
        }
        advance(); // consume ']'

        auto parent = navigate_intermediate_tables(root, root_meta, *path, header_line);
        if (!parent) {
            return std::unexpected(parent.error());
        }
        Table* cur = parent->first;
        MetaNode* meta = parent->second;
        const auto& last = path->back();
        const auto full_name = join_key_path(*path);

        const auto it = cur->find(last);
        if (it == cur->end()) {
            const auto inserted = cur->emplace(last, Value{Table{}});
            auto& child_meta = meta->children[last];
            child_meta.origin = TableOrigin::ExplicitTable;
            child_meta.defined_by_header = true;
            return std::pair{std::get_if<Table>(&inserted.first->second), &child_meta};
        }

        auto& child_meta = meta->children[last];
        auto* existing = std::get_if<Table>(&it->second);
        if (existing == nullptr) {
            return std::unexpected(
                std::format("line {}: duplicate table '{}'", header_line, full_name));
        }
        if (child_meta.defined_by_header) {
            return std::unexpected(
                std::format("line {}: duplicate table '{}'", header_line, full_name));
        }
        if (child_meta.origin == TableOrigin::InlineTable) {
            return std::unexpected(
                std::format("line {}: cannot extend inline table '{}'", header_line, full_name));
        }
        if (child_meta.origin == TableOrigin::DottedTable) {
            return std::unexpected(
                std::format("line {}: cannot reopen dotted table '{}'", header_line, full_name));
        }
        child_meta.origin = TableOrigin::ExplicitTable;
        child_meta.defined_by_header = true;
        return std::pair{existing, &child_meta};
    }

    [[nodiscard]] std::expected<std::pair<Table*, MetaNode*>, std::string>
    parse_array_of_tables_header(Table& root, MetaNode& root_meta) {
        const std::size_t header_line = line_;
        pos_ += 2; // consume "[["
        skip_horiz_ws();
        auto path = parse_key_path();
        if (!path) {
            return std::unexpected(
                std::format("line {}: invalid array-of-tables header", header_line));
        }
        skip_horiz_ws();
        if (peek() != ']' || peek(1) != ']') {
            return std::unexpected(
                std::format("line {}: unclosed array-of-tables header", header_line));
        }
        pos_ += 2; // consume "]]"

        auto parent = navigate_intermediate_tables(root, root_meta, *path, header_line);
        if (!parent) {
            return std::unexpected(parent.error());
        }
        Table* cur = parent->first;
        MetaNode* meta = parent->second;
        const auto& last = path->back();
        const auto full_name = join_key_path(*path);

        const auto it = cur->find(last);
        if (it == cur->end()) {
            TableArray arr;
            arr.emplace_back();
            const auto inserted = cur->emplace(last, Value{std::move(arr)});
            auto& child_meta = meta->children[last];
            child_meta.is_table_array = true;
            MetaNode elem_meta;
            elem_meta.origin = TableOrigin::ExplicitTable;
            elem_meta.defined_by_header = true;
            child_meta.array_elements.push_back(std::move(elem_meta));
            auto* inserted_arr = std::get_if<TableArray>(&inserted.first->second);
            return std::pair{&inserted_arr->back(), &child_meta.array_elements.back()};
        }

        auto& child_meta = meta->children[last];
        auto* existing_arr = std::get_if<TableArray>(&it->second);
        if (existing_arr == nullptr || !child_meta.is_table_array) {
            return std::unexpected(
                std::format("line {}: cannot define array of tables over existing key '{}'",
                            header_line, full_name));
        }
        existing_arr->emplace_back();
        MetaNode elem_meta;
        elem_meta.origin = TableOrigin::ExplicitTable;
        elem_meta.defined_by_header = true;
        child_meta.array_elements.push_back(std::move(elem_meta));
        return std::pair{&existing_arr->back(), &child_meta.array_elements.back()};
    }

    [[nodiscard]] std::expected<void, std::string>
    parse_key_value(Table& target, MetaNode& target_meta, std::size_t depth) {
        const std::size_t kv_line = line_;
        auto path = parse_key_path();
        if (!path) {
            return std::unexpected(path.error());
        }
        if (depth + path->size() > kMaxNestingDepth) {
            return std::unexpected(
                std::format("line {}: maximum nesting depth exceeded", kv_line));
        }
        skip_horiz_ws();
        if (eof() || peek() != '=') {
            return std::unexpected(std::format("line {}: expected '='", kv_line));
        }
        advance(); // consume '='
        skip_horiz_ws();

        auto val = parse_value(depth + (path->size() > 1 ? path->size() - 1 : 0));
        if (!val) {
            return std::unexpected(val.error());
        }

        Table* cur = &target;
        MetaNode* meta = &target_meta;
        for (std::size_t i = 0; i + 1 < path->size(); ++i) {
            const auto& seg = (*path)[i];
            const auto it = cur->find(seg);
            if (it == cur->end()) {
                const auto inserted = cur->emplace(seg, Value{Table{}});
                auto& child_meta = meta->children[seg];
                child_meta.origin = TableOrigin::DottedTable;
                cur = std::get_if<Table>(&inserted.first->second);
                meta = &child_meta;
                continue;
            }
            auto& child_meta = meta->children[seg];
            auto* existing_tbl = std::get_if<Table>(&it->second);
            if (existing_tbl == nullptr) {
                return std::unexpected(
                    std::format("line {}: key '{}' already defined as non-table", kv_line, seg));
            }
            if (child_meta.origin == TableOrigin::InlineTable) {
                return std::unexpected(
                    std::format("line {}: cannot extend inline table '{}'", kv_line, seg));
            }
            if (child_meta.defined_by_header) {
                return std::unexpected(std::format(
                    "line {}: cannot extend explicitly defined table '{}' via dotted key", kv_line,
                    seg));
            }
            cur = existing_tbl;
            meta = &child_meta;
        }

        const auto& leaf = path->back();
        if (cur->contains(leaf)) {
            return std::unexpected(std::format("line {}: duplicate key '{}'", kv_line, leaf));
        }
        const bool is_inline_tbl = std::holds_alternative<Table>(*val);
        cur->emplace(leaf, std::move(*val));
        if (is_inline_tbl) {
            meta->children[leaf].origin = TableOrigin::InlineTable;
        }
        return {};
    }

    std::string_view src_;
    std::size_t pos_ = 0;
    std::size_t line_ = 1;
};

// ---------------------------------------------------------------------------
// Editor-private lexing and formatting helpers
// ---------------------------------------------------------------------------

struct MultilineScanState {
    bool in_multiline_basic = false;
    bool in_multiline_literal = false;
    std::size_t bracket_depth = 0;
    std::size_t brace_depth = 0;

    [[nodiscard]] bool is_neutral() const noexcept {
        return !in_multiline_basic && !in_multiline_literal && bracket_depth == 0 &&
               brace_depth == 0;
    }
};

// Advances multiline state across a single line (starting at `start_col`).
// Returns the column index where a trailing `#` comment begins outside strings/brackets,
// or `std::string_view::npos` if none exists.
[[nodiscard]] std::size_t scan_line_state(std::string_view line, std::size_t start_col,
                                          MultilineScanState& st) noexcept {
    bool in_basic = false;
    bool in_literal = false;
    bool escaped = false;

    for (std::size_t i = start_col; i < line.size(); ++i) {
        const char c = line[i];

        if (st.in_multiline_basic) {
            if (escaped) {
                escaped = false;
                continue;
            }
            if (c == '\\') {
                escaped = true;
                continue;
            }
            if (c == '"' && i + 2 < line.size() && line[i + 1] == '"' && line[i + 2] == '"') {
                std::size_t qcount = 0;
                while (i + qcount < line.size() && line[i + qcount] == '"' && qcount < 5) {
                    ++qcount;
                }
                st.in_multiline_basic = false;
                i += qcount - 1;
            }
            continue;
        }

        if (st.in_multiline_literal) {
            if (c == '\'' && i + 2 < line.size() && line[i + 1] == '\'' && line[i + 2] == '\'') {
                std::size_t qcount = 0;
                while (i + qcount < line.size() && line[i + qcount] == '\'' && qcount < 5) {
                    ++qcount;
                }
                st.in_multiline_literal = false;
                i += qcount - 1;
            }
            continue;
        }

        if (in_basic) {
            if (escaped) {
                escaped = false;
            } else if (c == '\\') {
                escaped = true;
            } else if (c == '"') {
                in_basic = false;
            }
            continue;
        }

        if (in_literal) {
            if (c == '\'') {
                in_literal = false;
            }
            continue;
        }

        // Outside all strings.
        if (c == '#') {
            if (st.bracket_depth == 0 && st.brace_depth == 0) {
                return i;
            }
            return std::string_view::npos;
        }
        if (c == '"') {
            if (i + 2 < line.size() && line[i + 1] == '"' && line[i + 2] == '"') {
                st.in_multiline_basic = true;
                i += 2;
            } else {
                in_basic = true;
            }
            continue;
        }
        if (c == '\'') {
            if (i + 2 < line.size() && line[i + 1] == '\'' && line[i + 2] == '\'') {
                st.in_multiline_literal = true;
                i += 2;
            } else {
                in_literal = true;
            }
            continue;
        }
        if (c == '[') {
            ++st.bracket_depth;
        } else if (c == ']' && st.bracket_depth > 0) {
            --st.bracket_depth;
        } else if (c == '{') {
            ++st.brace_depth;
        } else if (c == '}' && st.brace_depth > 0) {
            --st.brace_depth;
        }
    }
    return std::string_view::npos;
}

// Extracts the trailing comment (including preceding spaces/tabs) starting at `#` column.
[[nodiscard]] std::string extract_trailing_comment(std::string_view line, std::size_t hash_col) {
    if (hash_col == std::string_view::npos || hash_col >= line.size()) {
        return {};
    }
    std::size_t start = hash_col;
    while (start > 0 && (line[start - 1] == ' ' || line[start - 1] == '\t')) {
        --start;
    }
    return std::string(line.substr(start));
}

// Parses a key path (bare, quoted, or dotted) from `text` starting at `pos`.
// Updates `pos` past the parsed key path (and trailing horizontal whitespace)
// and returns the exact unescaped key segments.
[[nodiscard]] std::optional<std::vector<std::string>>
parse_dotted_key_segments(std::string_view text, std::size_t& pos) {
    std::vector<std::string> segments;
    while (true) {
        while (pos < text.size() && (text[pos] == ' ' || text[pos] == '\t')) {
            ++pos;
        }
        if (pos >= text.size()) {
            return std::nullopt;
        }

        if (text[pos] == '"') {
            if (pos + 2 < text.size() && text[pos + 1] == '"' && text[pos + 2] == '"') {
                return std::nullopt;
            }
            ++pos;
            std::string seg;
            bool closed = false;
            while (pos < text.size()) {
                const char c = text[pos++];
                if (c == '"') {
                    closed = true;
                    break;
                }
                if (c == '\\' && pos < text.size()) {
                    const char esc = text[pos++];
                    switch (esc) {
                    case '"':
                        seg.push_back('"');
                        break;
                    case '\\':
                        seg.push_back('\\');
                        break;
                    case 'n':
                        seg.push_back('\n');
                        break;
                    case 't':
                        seg.push_back('\t');
                        break;
                    case 'r':
                        seg.push_back('\r');
                        break;
                    case 'b':
                        seg.push_back('\b');
                        break;
                    case 'f':
                        seg.push_back('\f');
                        break;
                    case 'u':
                    case 'U': {
                        const std::size_t count = (esc == 'u') ? 4u : 8u;
                        if (pos + count > text.size()) {
                            return std::nullopt;
                        }
                        std::uint32_t cp = 0;
                        for (std::size_t k = 0; k < count; ++k) {
                            if (!is_hex_digit(text[pos + k])) {
                                return std::nullopt;
                            }
                            cp = (cp << 4u) | hex_value(text[pos + k]);
                        }
                        pos += count;
                        if (!append_utf8(seg, cp)) {
                            return std::nullopt;
                        }
                        break;
                    }
                    default:
                        seg.push_back(esc);
                        break;
                    }
                } else {
                    seg.push_back(c);
                }
            }
            if (!closed) {
                return std::nullopt;
            }
            segments.push_back(std::move(seg));
        } else if (text[pos] == '\'') {
            if (pos + 2 < text.size() && text[pos + 1] == '\'' && text[pos + 2] == '\'') {
                return std::nullopt;
            }
            ++pos;
            const std::size_t start = pos;
            while (pos < text.size() && text[pos] != '\'') {
                ++pos;
            }
            if (pos >= text.size()) {
                return std::nullopt;
            }
            segments.emplace_back(text.substr(start, pos - start));
            ++pos;
        } else {
            const std::size_t start = pos;
            while (pos < text.size() && is_bare_key_char(text[pos])) {
                ++pos;
            }
            if (pos == start) {
                return std::nullopt;
            }
            segments.emplace_back(text.substr(start, pos - start));
        }

        while (pos < text.size() && (text[pos] == ' ' || text[pos] == '\t')) {
            ++pos;
        }
        if (pos < text.size() && text[pos] == '.') {
            ++pos;
            continue;
        }
        break;
    }
    return segments;
}

// Parses a key path (bare, quoted, or dotted) from the front of `text` for Editor indexing.
// Updates `pos` past the parsed key path and returns the normalized dotted key string.
[[nodiscard]] std::optional<std::string> parse_editor_key_path(std::string_view text,
                                                               std::size_t& pos) {
    auto segs = parse_dotted_key_segments(text, pos);
    if (!segs) {
        return std::nullopt;
    }
    return join_key_path(*segs);
}

enum class HeaderKind {
    None,
    StandardTable,
    ArrayOfTables,
};

struct ParsedHeader {
    HeaderKind kind = HeaderKind::None;
    std::string name;
    std::vector<std::string> segments;
};

[[nodiscard]] bool has_only_ws_or_comment(std::string_view rest) noexcept {
    std::size_t i = 0;
    while (i < rest.size() && (rest[i] == ' ' || rest[i] == '\t' || rest[i] == '\r')) {
        ++i;
    }
    return i == rest.size() || rest[i] == '#';
}

[[nodiscard]] ParsedHeader parse_editor_header_line(std::string_view trimmed_line) {
    if (trimmed_line.empty() || trimmed_line.front() != '[') {
        return {};
    }
    if (trimmed_line.size() >= 4 && trimmed_line[1] == '[') {
        std::size_t pos = 2;
        auto segs = parse_dotted_key_segments(trimmed_line, pos);
        if (!segs) {
            return {};
        }
        while (pos < trimmed_line.size() &&
               (trimmed_line[pos] == ' ' || trimmed_line[pos] == '\t')) {
            ++pos;
        }
        if (pos + 1 < trimmed_line.size() && trimmed_line[pos] == ']' &&
            trimmed_line[pos + 1] == ']' &&
            has_only_ws_or_comment(trimmed_line.substr(pos + 2))) {
            std::string joined = join_key_path(*segs);
            return ParsedHeader{HeaderKind::ArrayOfTables, std::move(joined), std::move(*segs)};
        }
        return {};
    }

    std::size_t pos = 1;
    auto segs = parse_dotted_key_segments(trimmed_line, pos);
    if (!segs) {
        return {};
    }
    while (pos < trimmed_line.size() && (trimmed_line[pos] == ' ' || trimmed_line[pos] == '\t')) {
        ++pos;
    }
    if (pos < trimmed_line.size() && trimmed_line[pos] == ']' &&
        has_only_ws_or_comment(trimmed_line.substr(pos + 1))) {
        std::string joined = join_key_path(*segs);
        return ParsedHeader{HeaderKind::StandardTable, std::move(joined), std::move(*segs)};
    }
    return {};
}

[[nodiscard]] std::string format_editor_key_segment(std::string_view seg) {
    if (is_valid_bare_key(seg)) {
        return std::string(seg);
    }
    const bool can_literal =
        seg.find('\'') == std::string_view::npos &&
        std::ranges::none_of(seg, [](char c) noexcept {
            return c == '\n' || c == '\r' || is_disallowed_control_char(c);
        });
    if (can_literal) {
        std::string out;
        out.reserve(seg.size() + 2);
        out.push_back('\'');
        out.append(seg);
        out.push_back('\'');
        return out;
    }
    std::string quoted;
    quoted.reserve(seg.size() + 2);
    quoted.push_back('"');
    for (const char c : seg) {
        switch (c) {
        case '"':
            quoted += "\\\"";
            break;
        case '\\':
            quoted += "\\\\";
            break;
        case '\n':
            quoted += "\\n";
            break;
        case '\r':
            quoted += "\\r";
            break;
        case '\t':
            quoted += "\\t";
            break;
        default:
            quoted.push_back(c);
            break;
        }
    }
    quoted.push_back('"');
    return quoted;
}

// Formats a section identifier for emitting a new `[...]` header.
// Preserves valid TOML dotted key syntax (e.g. `target.'cfg(windows)'.build` or
// `target."cfg(msvc)".dependencies`), while safely quoting unquoted flat dotted
// section paths such as `target.cfg(windows).build`.
[[nodiscard]] std::string format_editor_section_header(std::string_view section) {
    const auto trimmed = trim_horiz(section);
    std::size_t pos = 0;
    if (const auto segs = parse_dotted_key_segments(trimmed, pos);
        segs && !segs->empty() && pos == trimmed.size()) {
        return std::string(trimmed);
    }

    std::vector<std::string_view> parts;
    std::size_t start = 0;
    std::size_t paren_depth = 0;
    bool in_double = false;
    bool in_single = false;
    bool escaped = false;
    for (std::size_t i = 0; i < trimmed.size(); ++i) {
        const char c = trimmed[i];
        if (in_double) {
            if (escaped) {
                escaped = false;
            } else if (c == '\\') {
                escaped = true;
            } else if (c == '"') {
                in_double = false;
            }
            continue;
        }
        if (in_single) {
            if (c == '\'') {
                in_single = false;
            }
            continue;
        }
        if (c == '"') {
            in_double = true;
        } else if (c == '\'') {
            in_single = true;
        } else if (c == '(') {
            ++paren_depth;
        } else if (c == ')' && paren_depth > 0) {
            --paren_depth;
        } else if (c == '.' && paren_depth == 0) {
            parts.push_back(trimmed.substr(start, i - start));
            start = i + 1;
        }
    }
    parts.push_back(trimmed.substr(start));

    std::string out;
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (i > 0) {
            out.push_back('.');
        }
        out += format_editor_key_segment(trim_horiz(parts[i]));
    }
    return out;
}

[[nodiscard]] std::string format_editor_key(std::string_view key) {
    if (is_valid_bare_key(key)) {
        return std::string(key);
    }
    if (key.size() >= 2 && ((key.front() == '"' && key.back() == '"') ||
                            (key.front() == '\'' && key.back() == '\''))) {
        return std::string(key);
    }
    std::string quoted;
    quoted.reserve(key.size() + 2);
    quoted.push_back('"');
    for (const char c : key) {
        if (c == '"' || c == '\\') {
            quoted.push_back('\\');
        }
        quoted.push_back(c);
    }
    quoted.push_back('"');
    return quoted;
}

[[nodiscard]] std::vector<std::string> split_formatted_lines(std::string_view text) {
    std::vector<std::string> out;
    std::size_t pos = 0;
    while (true) {
        const auto nl = text.find('\n', pos);
        if (nl == std::string_view::npos) {
            auto part = text.substr(pos);
            if (!part.empty() && part.back() == '\r') {
                part.remove_suffix(1);
            }
            out.emplace_back(part);
            break;
        }
        auto part = text.substr(pos, nl - pos);
        if (!part.empty() && part.back() == '\r') {
            part.remove_suffix(1);
        }
        out.emplace_back(part);
        pos = nl + 1;
    }
    return out;
}

} // namespace

// ---------------------------------------------------------------------------
// Public `parse` implementation
// ---------------------------------------------------------------------------

std::expected<Document, std::string> parse(std::string_view input) {
    Parser parser(strip_utf8_bom(input));
    return parser.parse_document();
}

// ---------------------------------------------------------------------------
// Public `Editor` implementation
// ---------------------------------------------------------------------------

std::expected<Editor, std::string> Editor::parse(std::string_view input) {
    input = strip_utf8_bom(input);
    if (auto parsed = argo::toml::parse(input); !parsed) {
        return std::unexpected(parsed.error());
    }

    Editor editor;
    if (input.find("\r\n") != std::string_view::npos) {
        editor.line_ending_ = "\r\n";
    } else {
        editor.line_ending_ = "\n";
    }
    editor.trailing_newline_ = !input.empty() && input.back() == '\n';

    if (!input.empty()) {
        std::size_t pos = 0;
        while (pos < input.size()) {
            const auto nl = input.find('\n', pos);
            if (nl == std::string_view::npos) {
                auto line = input.substr(pos);
                if (!line.empty() && line.back() == '\r') {
                    line.remove_suffix(1);
                }
                editor.lines_.emplace_back(line);
                break;
            }
            auto line = input.substr(pos, nl - pos);
            if (!line.empty() && line.back() == '\r') {
                line.remove_suffix(1);
            }
            editor.lines_.emplace_back(line);
            pos = nl + 1;
        }
    }

    editor.reindex();
    return editor;
}

void Editor::reindex() {
    sections_.clear();

    SectionSpan root_span;
    root_span.name = "";
    root_span.is_root = true;
    root_span.header_line = 0;
    root_span.end_line = 0;
    root_span.has_lines = false;
    sections_.push_back(std::move(root_span));

    std::optional<std::size_t> active_section = std::size_t{0};
    MultilineScanState state;
    bool in_multiline_entry = false;
    std::optional<std::size_t> active_key_index = std::nullopt;

    for (std::size_t i = 0; i < lines_.size(); ++i) {
        const std::string_view line = lines_[i];

        if (in_multiline_entry) {
            const auto hash_col = scan_line_state(line, 0, state);
            if (active_section.has_value()) {
                auto& sec = sections_[*active_section];
                sec.end_line = i;
                sec.has_lines = true;
                if (active_key_index.has_value() && *active_key_index < sec.keys.size()) {
                    auto& ks = sec.keys[*active_key_index];
                    ks.end_line = i;
                    if (state.is_neutral()) {
                        ks.trailing_comment = extract_trailing_comment(line, hash_col);
                    }
                }
                if (state.is_neutral()) {
                    in_multiline_entry = false;
                    active_key_index.reset();
                }
            } else if (state.is_neutral()) {
                in_multiline_entry = false;
                active_key_index.reset();
            }
            continue;
        }

        const auto trimmed = trim_horiz(line);

        // Blank or comment-only line belongs to the active section (if any).
        if (trimmed.empty() || trimmed.front() == '#') {
            if (active_section.has_value()) {
                auto& sec = sections_[*active_section];
                sec.end_line = i;
                sec.has_lines = true;
            }
            continue;
        }

        // Check for `[section]` or `[[array_of_tables]]` headers.
        if (trimmed.front() == '[') {
            auto hdr = parse_editor_header_line(trimmed);
            if (hdr.kind == HeaderKind::StandardTable) {
                SectionSpan span;
                span.name = std::move(hdr.name);
                span.path_segments = std::move(hdr.segments);
                span.is_root = false;
                span.header_line = i;
                span.end_line = i;
                span.has_lines = true;
                sections_.push_back(std::move(span));
                active_section = sections_.size() - 1;
                continue;
            }
            if (hdr.kind == HeaderKind::ArrayOfTables) {
                // Close any active standard section so `[[...]]` keys never leak into it.
                active_section.reset();
                continue;
            }
        }

        // Parse a key-value assignment line.
        std::size_t indent_len = 0;
        while (indent_len < line.size() && (line[indent_len] == ' ' || line[indent_len] == '\t')) {
            ++indent_len;
        }

        std::size_t pos = indent_len;
        auto parsed_key = parse_editor_key_path(line, pos);
        if (!parsed_key) {
            (void)scan_line_state(line, 0, state);
            if (!state.is_neutral()) {
                in_multiline_entry = true;
                active_key_index.reset();
            }
            if (active_section.has_value()) {
                auto& sec = sections_[*active_section];
                sec.end_line = i;
                sec.has_lines = true;
            }
            continue;
        }

        const std::size_t key_end = pos;
        while (pos < line.size() && (line[pos] == ' ' || line[pos] == '\t')) {
            ++pos;
        }
        if (pos >= line.size() || line[pos] != '=') {
            (void)scan_line_state(line, 0, state);
            if (!state.is_neutral()) {
                in_multiline_entry = true;
                active_key_index.reset();
            }
            if (active_section.has_value()) {
                auto& sec = sections_[*active_section];
                sec.end_line = i;
                sec.has_lines = true;
            }
            continue;
        }

        const std::size_t val_start = pos + 1;
        const auto hash_col = scan_line_state(line, val_start, state);

        if (active_section.has_value()) {
            auto& sec = sections_[*active_section];
            sec.end_line = i;
            sec.has_lines = true;

            KeySpan ks;
            ks.normalized_key = std::move(*parsed_key);
            ks.raw_key = std::string(trim_horiz(line.substr(indent_len, key_end - indent_len)));
            ks.indent = std::string(line.substr(0, indent_len));
            ks.start_line = i;
            ks.end_line = i;
            if (state.is_neutral()) {
                ks.trailing_comment = extract_trailing_comment(line, hash_col);
            } else {
                in_multiline_entry = true;
                active_key_index = sec.keys.size();
            }
            sec.keys.push_back(std::move(ks));
        } else if (!state.is_neutral()) {
            in_multiline_entry = true;
        }
    }
}

void Editor::set_entry(std::string_view section, std::string_view key,
                       std::string_view formatted_value) {
    // Normalize target section name and exact path segments if valid TOML key path.
    std::string norm_section(section);
    std::optional<std::vector<std::string>> target_segments;
    if (!section.empty()) {
        std::size_t p = 0;
        if (auto segs = parse_dotted_key_segments(section, p); segs && p == section.size()) {
            norm_section = join_key_path(*segs);
            target_segments = std::move(*segs);
        }
    }

    // Normalize target key name if needed.
    std::string norm_key(key);
    {
        std::size_t p = 0;
        if (auto parsed = parse_editor_key_path(key, p); parsed && p == key.size()) {
            norm_key = std::move(*parsed);
        }
    }

    auto make_replacement_lines = [formatted_value](std::string_view indent,
                                                    std::string_view key_text,
                                                    std::string_view trailing_comment) {
        auto val_lines = split_formatted_lines(formatted_value);
        std::vector<std::string> out;
        out.reserve(val_lines.size());
        for (std::size_t i = 0; i < val_lines.size(); ++i) {
            if (i == 0) {
                out.push_back(std::format("{}{} = {}", indent, key_text, val_lines[i]));
            } else {
                out.push_back(std::move(val_lines[i]));
            }
        }
        if (!out.empty() && !trailing_comment.empty()) {
            out.back() += trailing_comment;
        }
        return out;
    };

    // Locate matching section span (exact segment match preferred; flat name fallback for
    // callers passing unquoted dotted names like `target.cfg(windows).build`).
    std::optional<std::size_t> sec_idx;
    if (norm_section.empty()) {
        sec_idx = std::size_t{0};
    } else {
        if (target_segments.has_value()) {
            for (std::size_t i = 0; i < sections_.size(); ++i) {
                if (!sections_[i].is_root && sections_[i].path_segments == *target_segments) {
                    sec_idx = i;
                    break;
                }
            }
        }
        if (!sec_idx.has_value()) {
            for (std::size_t i = 0; i < sections_.size(); ++i) {
                if (!sections_[i].is_root && sections_[i].name == norm_section) {
                    sec_idx = i;
                    break;
                }
            }
        }
    }

    // Case A: Section & key both exist -> replace in place preserving indentation & trailing
    // comment.
    if (sec_idx.has_value()) {
        const auto& sec = sections_[*sec_idx];
        for (const auto& ks : sec.keys) {
            if (ks.normalized_key == norm_key || ks.raw_key == key) {
                auto repl = make_replacement_lines(ks.indent, ks.raw_key, ks.trailing_comment);
                const auto erase_begin =
                    lines_.begin() + static_cast<std::ptrdiff_t>(ks.start_line);
                const auto erase_end =
                    lines_.begin() + static_cast<std::ptrdiff_t>(ks.end_line + 1);
                const auto insert_pos = lines_.erase(erase_begin, erase_end);
                lines_.insert(insert_pos, std::make_move_iterator(repl.begin()),
                              std::make_move_iterator(repl.end()));
                reindex();
                return;
            }
        }

        // Case B: Section exists, key absent.
        if (!sec.is_root || !lines_.empty()) {
            std::size_t insert_line = 0;
            if (sec.is_root) {
                if (!sec.has_lines) {
                    insert_line = 0;
                } else {
                    // Insert after last non-blank, non-comment line in root section; if root has
                    // only comments/blanks, insert before trailing blank lines preceding the first
                    // section header.
                    bool found = false;
                    for (std::size_t idx = sec.end_line + 1; idx > 0; --idx) {
                        const auto t = trim_horiz(lines_[idx - 1]);
                        if (!t.empty() && t.front() != '#') {
                            insert_line = idx;
                            found = true;
                            break;
                        }
                    }
                    if (!found) {
                        insert_line = sec.end_line + 1;
                        while (insert_line > 0 && trim_horiz(lines_[insert_line - 1]).empty()) {
                            --insert_line;
                        }
                    }
                    if (!sec.keys.empty()) {
                        insert_line = std::max(insert_line, sec.keys.back().end_line + 1);
                    }
                }
            } else {
                // Walk backward from end of section down to header_line.
                insert_line = sec.header_line + 1;
                for (std::size_t idx = sec.end_line; idx > sec.header_line; --idx) {
                    const auto t = trim_horiz(lines_[idx]);
                    if (!t.empty() && t.front() != '#') {
                        insert_line = idx + 1;
                        break;
                    }
                }
                if (!sec.keys.empty()) {
                    insert_line = std::max(insert_line, sec.keys.back().end_line + 1);
                }
            }

            const auto formatted_key = format_editor_key(key);
            auto repl = make_replacement_lines("", formatted_key, "");
            const auto pos = lines_.begin() + static_cast<std::ptrdiff_t>(insert_line);
            lines_.insert(pos, std::make_move_iterator(repl.begin()),
                          std::make_move_iterator(repl.end()));
            if (lines_.size() == repl.size()) {
                trailing_newline_ = true;
            }
            reindex();
            return;
        }
    }

    // Case C: Section does not exist (or empty root file) -> append at EOF.
    const auto formatted_key = format_editor_key(key);
    auto repl = make_replacement_lines("", formatted_key, "");
    if (!norm_section.empty()) {
        if (!lines_.empty() && !trim_horiz(lines_.back()).empty()) {
            lines_.emplace_back();
        }
        lines_.push_back(std::format("[{}]", format_editor_section_header(section)));
    }
    for (auto& line : repl) {
        lines_.push_back(std::move(line));
    }
    trailing_newline_ = true;
    reindex();
}

bool Editor::remove_entry(std::string_view section, std::string_view key) {
    std::string norm_section(section);
    std::optional<std::vector<std::string>> target_segments;
    if (!section.empty()) {
        std::size_t p = 0;
        if (auto segs = parse_dotted_key_segments(section, p); segs && p == section.size()) {
            norm_section = join_key_path(*segs);
            target_segments = std::move(*segs);
        }
    }

    std::string norm_key(key);
    {
        std::size_t p = 0;
        if (auto parsed = parse_editor_key_path(key, p); parsed && p == key.size()) {
            norm_key = std::move(*parsed);
        }
    }

    const SectionSpan* matched_sec = nullptr;
    if (norm_section.empty()) {
        if (!sections_.empty()) {
            matched_sec = &sections_[0];
        }
    } else {
        if (target_segments.has_value()) {
            for (const auto& sec : sections_) {
                if (!sec.is_root && sec.path_segments == *target_segments) {
                    matched_sec = &sec;
                    break;
                }
            }
        }
        if (matched_sec == nullptr) {
            for (const auto& sec : sections_) {
                if (!sec.is_root && sec.name == norm_section) {
                    matched_sec = &sec;
                    break;
                }
            }
        }
    }

    if (matched_sec == nullptr) {
        return false;
    }
    for (const auto& ks : matched_sec->keys) {
        if (ks.normalized_key == norm_key || ks.raw_key == key) {
            const auto erase_begin = lines_.begin() + static_cast<std::ptrdiff_t>(ks.start_line);
            const auto erase_end = lines_.begin() + static_cast<std::ptrdiff_t>(ks.end_line + 1);
            lines_.erase(erase_begin, erase_end);
            reindex();
            return true;
        }
    }
    return false;
}

std::string Editor::render() const {
    if (lines_.empty()) {
        return {};
    }
    std::string out;
    for (std::size_t i = 0; i < lines_.size(); ++i) {
        if (i > 0) {
            out += line_ending_;
        }
        out += lines_[i];
    }
    if (trailing_newline_) {
        out += line_ending_;
    }
    return out;
}

std::expected<Document, std::string> Editor::validate() const {
    return argo::toml::parse(render());
}

} // namespace argo::toml
