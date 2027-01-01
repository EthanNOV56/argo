export module argo.build.doc;

import std;
import argo.fs;
import argo.json;
import argo.scanner;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.build.doc`)
// Pure C++23 module documentation extractor and offline static HTML + JSON
// search-index generator. Extracts `export module`, module/item doc comments,
// and exported declarations (namespaces, concepts, structs, classes, enums,
// type aliases, functions/templates, constants) without parsing function bodies.
// ---------------------------------------------------------------------------

export namespace argo::build::doc {

enum class DocItemKind : std::uint8_t {
    ReExport,
    Namespace,
    Concept,
    Struct,
    Class,
    Enum,
    TypeAlias,
    Function,
    Constant,
};

[[nodiscard]] std::string_view doc_item_kind_name(DocItemKind kind) noexcept;

struct DocItem {
    DocItemKind kind = DocItemKind::Function;
    std::string name = {};
    std::string qualified = {};
    std::string signature = {};
    std::string doc_comment = {};
    std::size_t line = 0;
};

struct ModuleDoc {
    std::string module_name = {};
    std::string rel_path = {};
    std::string overview = {};
    std::vector<std::string> imports = {};
    std::vector<std::string> reexports = {};
    std::vector<DocItem> items = {};
};

struct PackageDocInput {
    std::string package_name = {};
    std::string version = {};
    std::string description = {};
    std::vector<ModuleDoc> modules = {};
};

struct DocGenSummary {
    std::filesystem::path index_html = {};
    std::filesystem::path search_index_json = {};
    std::vector<std::filesystem::path> generated_files = {};
    std::size_t module_count = 0;
    std::size_t item_count = 0;
};

// Strictly escapes `&`, `<`, `>`, `"`, `'` for safe HTML text and attributes.
[[nodiscard]] std::string html_escape(std::string_view text);

// Renders a safe subset of Markdown (headings, paragraphs, bullet lists,
// fenced code blocks, inline code, and scheme-validated links) to HTML.
[[nodiscard]] std::string render_markdown_safe(std::string_view markdown);

// Converts a C++23 module or partition name (e.g. `argo.semver`, `mod:part`)
// into a safe flat HTML filename (`argo.semver.html`, `mod--part.html`).
[[nodiscard]] std::string sanitize_module_filename(std::string_view module_name);

// Extracts module metadata, doc comments, and exported declarations from C++23 source.
[[nodiscard]] ModuleDoc extract_module_docs(std::string_view source_text,
                                            std::string_view rel_path = {});

// Convenience helper reading a `.cppm` file from disk and extracting its docs.
[[nodiscard]] std::expected<ModuleDoc, std::string>
extract_module_docs_from_file(const std::filesystem::path& file_path,
                              const std::filesystem::path& base_dir = {});

// Atomically generates `index.html`, per-module `<module>.html` pages, and
// `search-index.json` under `out_dir`.
[[nodiscard]] std::expected<DocGenSummary, std::string>
generate_docs(std::span<const PackageDocInput> packages, const std::filesystem::path& out_dir);

} // namespace argo::build::doc

// ---------------------------------------------------------------------------
// Module-private lexer, declaration extractor, and HTML/JSON generators
// ---------------------------------------------------------------------------

namespace argo::build::doc {

namespace {

// --- Small string helpers --------------------------------------------------

[[nodiscard]] bool is_ascii_space(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f';
}

[[nodiscard]] bool is_horiz_space(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\r';
}

[[nodiscard]] bool is_ident_start(char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

[[nodiscard]] bool is_ident_continue(char c) noexcept {
    return is_ident_start(c) || (c >= '0' && c <= '9');
}

[[nodiscard]] std::string_view trim_ascii(std::string_view sv) noexcept {
    while (!sv.empty() && is_ascii_space(sv.front())) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && is_ascii_space(sv.back())) {
        sv.remove_suffix(1);
    }
    return sv;
}

[[nodiscard]] std::string_view trim_horiz(std::string_view sv) noexcept {
    while (!sv.empty() && is_horiz_space(sv.front())) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && is_horiz_space(sv.back())) {
        sv.remove_suffix(1);
    }
    return sv;
}

[[nodiscard]] bool is_decorative_rule(std::string_view line) noexcept {
    const auto t = trim_horiz(line);
    if (t.size() < 3) {
        return false;
    }
    return std::ranges::all_of(t, [](char c) {
        return c == '-' || c == '=' || c == '*' || c == '_' || c == '/' || c == ' ';
    });
}

[[nodiscard]] std::string clean_comment_lines(const std::vector<std::string>& raw_lines) {
    std::vector<std::string> kept;
    kept.reserve(raw_lines.size());
    for (const auto& line : raw_lines) {
        if (is_decorative_rule(line)) {
            continue;
        }
        kept.push_back(line);
    }
    // Trim leading/trailing empty lines.
    std::size_t first = 0;
    while (first < kept.size() && trim_horiz(kept[first]).empty()) {
        ++first;
    }
    std::size_t last = kept.size();
    while (last > first && trim_horiz(kept[last - 1]).empty()) {
        --last;
    }
    std::string out;
    for (std::size_t i = first; i < last; ++i) {
        if (i > first) {
            out.push_back('\n');
        }
        out += kept[i];
    }
    return out;
}

[[nodiscard]] std::string strip_single_leading_space(std::string_view sv) {
    if (!sv.empty() && sv.front() == ' ') {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && sv.back() == '\r') {
        sv.remove_suffix(1);
    }
    return std::string(sv);
}

[[nodiscard]] std::string clean_block_doc(std::string_view body) {
    std::vector<std::string> lines;
    std::size_t pos = 0;
    while (pos <= body.size()) {
        const auto nl = body.find('\n', pos);
        std::string_view line =
            (nl == std::string_view::npos) ? body.substr(pos) : body.substr(pos, nl - pos);
        while (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        std::string_view stripped = line;
        while (!stripped.empty() && (stripped.front() == ' ' || stripped.front() == '\t')) {
            stripped.remove_prefix(1);
        }
        if (!stripped.empty() && stripped.front() == '*') {
            stripped.remove_prefix(1);
            lines.push_back(strip_single_leading_space(stripped));
        } else {
            lines.push_back(std::string(stripped));
        }
        if (nl == std::string_view::npos) {
            break;
        }
        pos = nl + 1;
    }
    return clean_comment_lines(lines);
}

// --- Lexer -----------------------------------------------------------------

enum class TokKind : std::uint8_t {
    ModuleDoc,
    ItemDoc,
    BlankLine,
    Ident,
    Number,
    StringLit,
    CharLit,
    Punct,
};

struct Tok {
    TokKind kind = TokKind::Punct;
    std::string text = {};
    std::size_t line = 1;
};

[[nodiscard]] std::vector<Tok> lex_source(std::string_view src) {
    std::vector<Tok> tokens;
    std::size_t i = 0;
    std::size_t line = 1;
    bool at_line_start = true;
    int consecutive_newlines = 0;

    const auto advance = [&](std::size_t n) {
        for (std::size_t k = 0; k < n && i < src.size(); ++k, ++i) {
            if (src[i] == '\n') {
                ++line;
                at_line_start = true;
            } else if (!is_horiz_space(src[i])) {
                at_line_start = false;
            }
        }
    };

    const auto emit_blank_if_needed = [&]() {
        if (consecutive_newlines >= 2 && !tokens.empty() &&
            tokens.back().kind != TokKind::BlankLine) {
            tokens.push_back(Tok{TokKind::BlankLine, {}, line});
        }
        consecutive_newlines = 0;
    };

    while (i < src.size()) {
        const char ch = src[i];

        // Whitespace
        if (ch == '\n') {
            ++consecutive_newlines;
            advance(1);
            continue;
        }
        if (is_horiz_space(ch) || ch == '\v' || ch == '\f') {
            advance(1);
            continue;
        }

        // Preprocessor directive at start of line
        if (ch == '#' && at_line_start) {
            emit_blank_if_needed();
            while (i < src.size()) {
                if (src[i] == '\\' && i + 1 < src.size() && src[i + 1] == '\n') {
                    advance(2);
                    continue;
                }
                if (src[i] == '\\' && i + 2 < src.size() && src[i + 1] == '\r' &&
                    src[i + 2] == '\n') {
                    advance(3);
                    continue;
                }
                if (src[i] == '\n') {
                    break;
                }
                advance(1);
            }
            continue;
        }

        // Line comments: `//!`, `///`, or contiguous `//`
        if (ch == '/' && i + 1 < src.size() && src[i + 1] == '/') {
            emit_blank_if_needed();
            const std::size_t start_line = line;
            const bool is_mod_doc = (i + 2 < src.size() && src[i + 2] == '!');
            const bool is_triple = !is_mod_doc && (i + 2 < src.size() && src[i + 2] == '/' &&
                                                   !(i + 3 < src.size() && src[i + 3] == '/'));

            std::vector<std::string> lines;
            while (i + 1 < src.size() && src[i] == '/' && src[i + 1] == '/') {
                const bool cur_mod = (i + 2 < src.size() && src[i + 2] == '!');
                const bool cur_triple = !cur_mod && (i + 2 < src.size() && src[i + 2] == '/' &&
                                                     !(i + 3 < src.size() && src[i + 3] == '/'));
                if (cur_mod != is_mod_doc || (is_triple && !cur_triple)) {
                    break;
                }
                const std::size_t prefix_len = (cur_mod || cur_triple) ? 3 : 2;
                advance(prefix_len);
                const std::size_t body_start = i;
                while (i < src.size() && src[i] != '\n') {
                    ++i;
                }
                lines.push_back(strip_single_leading_space(src.substr(body_start, i - body_start)));
                if (i < src.size() && src[i] == '\n') {
                    advance(1);
                }
                // Look ahead across horizontal whitespace on the next line.
                std::size_t peek = i;
                while (peek < src.size() && is_horiz_space(src[peek])) {
                    ++peek;
                }
                if (peek + 1 < src.size() && src[peek] == '/' && src[peek + 1] == '/') {
                    const bool next_mod = (peek + 2 < src.size() && src[peek + 2] == '!');
                    const bool next_triple =
                        !next_mod && (peek + 2 < src.size() && src[peek + 2] == '/' &&
                                      !(peek + 3 < src.size() && src[peek + 3] == '/'));
                    if (next_mod == is_mod_doc && (!is_triple || next_triple)) {
                        advance(peek - i);
                        continue;
                    }
                }
                break;
            }
            const std::string cleaned = clean_comment_lines(lines);
            if (!cleaned.empty()) {
                tokens.push_back(
                    Tok{is_mod_doc ? TokKind::ModuleDoc : TokKind::ItemDoc, cleaned, start_line});
            }
            // The line comment already consumed its trailing newline, so a single
            // subsequent empty line (`\n`) constitutes a blank line separator.
            if (at_line_start) {
                consecutive_newlines = 1;
            }
            continue;
        }

        // Block comments: `/*! ... */`, `/** ... */`, or normal `/* ... */`
        if (ch == '/' && i + 1 < src.size() && src[i + 1] == '*') {
            emit_blank_if_needed();
            const std::size_t start_line = line;
            const bool is_mod_doc = (i + 2 < src.size() && src[i + 2] == '!');
            const bool is_item_doc =
                !is_mod_doc && (i + 2 < src.size() && src[i + 2] == '*' &&
                                !(i + 3 < src.size() && (src[i + 3] == '/' || src[i + 3] == '*')));
            advance(is_mod_doc || is_item_doc ? 3 : 2);
            const std::size_t body_start = i;
            while (i + 1 < src.size() && !(src[i] == '*' && src[i + 1] == '/')) {
                advance(1);
            }
            const std::size_t body_end = i;
            if (i + 1 < src.size()) {
                advance(2);
            }
            if (is_mod_doc || is_item_doc) {
                const std::string cleaned =
                    clean_block_doc(src.substr(body_start, body_end - body_start));
                if (!cleaned.empty()) {
                    tokens.push_back(Tok{is_mod_doc ? TokKind::ModuleDoc : TokKind::ItemDoc,
                                         cleaned, start_line});
                }
            }
            continue;
        }

        emit_blank_if_needed();
        const std::size_t tok_line = line;

        // Raw string literals: R"delim(...)delim" (with optional encoding prefix)
        if ((ch == 'R' && i + 1 < src.size() && src[i + 1] == '"') ||
            ((ch == 'L' || ch == 'u' || ch == 'U') && i + 2 < src.size() && src[i + 1] == 'R' &&
             src[i + 2] == '"') ||
            (ch == 'u' && i + 3 < src.size() && src[i + 1] == '8' && src[i + 2] == 'R' &&
             src[i + 3] == '"')) {
            const std::size_t start = i;
            while (i < src.size() && src[i] != '"') {
                advance(1);
            }
            advance(1); // skip '"'
            const std::size_t delim_start = i;
            while (i < src.size() && src[i] != '(') {
                advance(1);
            }
            const std::string_view delim = src.substr(delim_start, i - delim_start);
            if (i < src.size()) {
                advance(1); // skip '('
            }
            const std::string close_seq = std::format("){}\"", delim);
            const auto found = src.find(close_seq, i);
            if (found == std::string_view::npos) {
                advance(src.size() - i);
            } else {
                advance((found - i) + close_seq.size());
            }
            tokens.push_back(
                Tok{TokKind::StringLit, std::string(src.substr(start, i - start)), tok_line});
            continue;
        }

        // Standard string literal
        if (ch == '"') {
            const std::size_t start = i;
            advance(1);
            while (i < src.size() && src[i] != '"') {
                if (src[i] == '\\' && i + 1 < src.size()) {
                    advance(2);
                } else {
                    advance(1);
                }
            }
            if (i < src.size()) {
                advance(1);
            }
            tokens.push_back(
                Tok{TokKind::StringLit, std::string(src.substr(start, i - start)), tok_line});
            continue;
        }

        // Char literal
        if (ch == '\'') {
            const std::size_t start = i;
            advance(1);
            while (i < src.size() && src[i] != '\'') {
                if (src[i] == '\\' && i + 1 < src.size()) {
                    advance(2);
                } else {
                    advance(1);
                }
            }
            if (i < src.size()) {
                advance(1);
            }
            tokens.push_back(
                Tok{TokKind::CharLit, std::string(src.substr(start, i - start)), tok_line});
            continue;
        }

        // Numeric literal (including C++14 digit separators like 1'000)
        if (ch >= '0' && ch <= '9') {
            const std::size_t start = i;
            advance(1);
            while (i < src.size()) {
                const char c = src[i];
                if (is_ident_continue(c) || c == '.') {
                    advance(1);
                } else if (c == '\'' && i + 1 < src.size() && is_ident_continue(src[i + 1])) {
                    advance(2);
                } else {
                    break;
                }
            }
            tokens.push_back(
                Tok{TokKind::Number, std::string(src.substr(start, i - start)), tok_line});
            continue;
        }

        // Identifier
        if (is_ident_start(ch)) {
            const std::size_t start = i;
            advance(1);
            while (i < src.size() && is_ident_continue(src[i])) {
                advance(1);
            }
            tokens.push_back(
                Tok{TokKind::Ident, std::string(src.substr(start, i - start)), tok_line});
            continue;
        }

        // Multi-char punctuation (keeping `<` and `>` as single chars for template parsing!)
        if (i + 2 < src.size() && src.substr(i, 3) == "...") {
            advance(3);
            tokens.push_back(Tok{TokKind::Punct, "...", tok_line});
            continue;
        }
        if (i + 1 < src.size()) {
            const std::string_view two = src.substr(i, 2);
            if (two == "::" || two == "->" || two == "==" || two == "!=" || two == "&&" ||
                two == "||") {
                advance(2);
                tokens.push_back(Tok{TokKind::Punct, std::string(two), tok_line});
                continue;
            }
        }

        // Single-char punctuation
        std::string p(1, ch);
        advance(1);
        tokens.push_back(Tok{TokKind::Punct, std::move(p), tok_line});
    }

    return tokens;
}

// --- Signature formatting helper -------------------------------------------

[[nodiscard]] bool is_doc_or_blank(const Tok& t) noexcept {
    return t.kind == TokKind::ModuleDoc || t.kind == TokKind::ItemDoc ||
           t.kind == TokKind::BlankLine;
}

[[nodiscard]] std::string format_tokens(std::span<const Tok> toks, std::size_t from,
                                        std::size_t to) {
    std::string out;
    std::string prev;
    TokKind prev_kind = TokKind::Punct;
    bool has_prev = false;

    for (std::size_t i = from; i < to && i < toks.size(); ++i) {
        if (is_doc_or_blank(toks[i])) {
            continue;
        }
        const std::string& cur = toks[i].text;
        const TokKind cur_kind = toks[i].kind;
        if (has_prev) {
            bool need_space = true;
            if (cur == "::" || prev == "::" || cur == "," || cur == ";" || cur == ")" ||
                cur == "]" || cur == ">" || prev == "(" || prev == "[" || prev == "<" ||
                cur == "." || prev == "." || cur == "->" || prev == "->" || prev == "~" ||
                cur == "...") {
                need_space = false;
            }
            if ((cur == "(" && (prev_kind == TokKind::Ident || prev == ")")) ||
                (cur == "[" && (prev == "[" || prev_kind == TokKind::Ident)) ||
                (cur == "<" && prev_kind == TokKind::Ident && prev != "template" &&
                 prev != "operator" && prev != "return")) {
                need_space = false;
            }
            if (prev == "template" && cur == "<") {
                need_space = true;
            }
            if (prev == "," || prev == "=") {
                need_space = true;
            }
            if (cur == "=" || cur == ":") {
                need_space = true;
            }
            if (prev == ":" && cur != ":") {
                need_space = true;
            }
            if ((prev == "&" || prev == "*") &&
                (cur == "&" || cur == "*" || cur == "," || cur == ")")) {
                need_space = false;
            }
            if ((cur == "&" || cur == "*") && (prev_kind == TokKind::Ident || prev == ">")) {
                need_space = false;
            }
            if (need_space) {
                out.push_back(' ');
            }
        }
        out += cur;
        prev = cur;
        prev_kind = cur_kind;
        has_prev = true;
    }
    return std::string(trim_ascii(out));
}

// --- Scope and skipping helpers --------------------------------------------

enum class ScopeKind : std::uint8_t {
    ExportNamespace,
    NormalNamespace,
    ExportGroup,
};

struct ScopeFrame {
    ScopeKind kind = ScopeKind::NormalNamespace;
    std::string prefix = {};
    int open_depth = 0;
};

[[nodiscard]] bool in_export_scope(const std::vector<ScopeFrame>& scopes) noexcept {
    return std::ranges::any_of(scopes, [](const ScopeFrame& f) {
        return f.kind == ScopeKind::ExportNamespace || f.kind == ScopeKind::ExportGroup;
    });
}

[[nodiscard]] std::string current_ns_prefix(const std::vector<ScopeFrame>& scopes) {
    std::string out;
    for (const auto& f : scopes) {
        if (f.prefix.empty()) {
            continue;
        }
        if (!out.empty()) {
            out += "::";
        }
        out += f.prefix;
    }
    return out;
}

[[nodiscard]] std::string qualify_name(std::string_view ns_prefix, std::string_view name) {
    if (ns_prefix.empty()) {
        return std::string(name);
    }
    return std::format("{}::{}", ns_prefix, name);
}

// Advances `i` past a balanced delimiter pair starting at `toks[i] == open`.
void skip_balanced(std::span<const Tok> toks, std::size_t& i, std::string_view open,
                   std::string_view close) {
    if (i >= toks.size() || toks[i].text != open) {
        return;
    }
    int depth = 0;
    while (i < toks.size()) {
        if (toks[i].text == open) {
            ++depth;
        } else if (toks[i].text == close) {
            --depth;
            if (depth == 0) {
                ++i;
                return;
            }
        }
        ++i;
    }
}

// Advances `i` past `template < ... >` honoring nested `< >` and `(...)`.
void skip_template_header(std::span<const Tok> toks, std::size_t& i) {
    if (i >= toks.size() || toks[i].text != "<") {
        return;
    }
    int angle = 0;
    int paren = 0;
    int bracket = 0;
    while (i < toks.size()) {
        const auto& t = toks[i].text;
        if (t == "(") {
            ++paren;
        } else if (t == ")" && paren > 0) {
            --paren;
        } else if (t == "[") {
            ++bracket;
        } else if (t == "]" && bracket > 0) {
            --bracket;
        } else if (paren == 0 && bracket == 0) {
            if (t == "<") {
                ++angle;
            } else if (t == ">") {
                --angle;
                if (angle == 0) {
                    ++i;
                    return;
                }
            }
        }
        ++i;
    }
}

// Advances `i` past `[[ ... ]]` attributes.
void skip_attributes(std::span<const Tok> toks, std::size_t& i) {
    while (i + 1 < toks.size() && toks[i].text == "[" && toks[i + 1].text == "[") {
        skip_balanced(toks, i, "[", "]");
        while (i < toks.size() && is_doc_or_blank(toks[i])) {
            ++i;
        }
    }
}

// Advances `i` past a statement ending at `;` or a balanced `{ ... }` block.
void skip_statement(std::span<const Tok> toks, std::size_t& i) {
    int paren = 0;
    int bracket = 0;
    while (i < toks.size()) {
        const auto& t = toks[i].text;
        if (t == "(") {
            ++paren;
            ++i;
        } else if (t == ")") {
            if (paren > 0) {
                --paren;
            }
            ++i;
        } else if (t == "[") {
            ++bracket;
            ++i;
        } else if (t == "]") {
            if (bracket > 0) {
                --bracket;
            }
            ++i;
        } else if (paren == 0 && bracket == 0 && t == "{") {
            skip_balanced(toks, i, "{", "}");
            if (i < toks.size() && toks[i].text == ";") {
                ++i;
            }
            return;
        } else if (paren == 0 && bracket == 0 && t == ";") {
            ++i;
            return;
        } else if (paren == 0 && bracket == 0 && t == "}") {
            // Do not consume enclosing scope's closing brace.
            return;
        } else {
            ++i;
        }
    }
}

[[nodiscard]] bool is_decl_specifier(std::string_view word) noexcept {
    return word == "inline" || word == "constexpr" || word == "consteval" || word == "constinit" ||
           word == "static" || word == "extern" || word == "virtual" || word == "explicit" ||
           word == "friend" || word == "mutable" || word == "thread_local";
}

[[nodiscard]] bool is_paren_keyword(std::string_view word) noexcept {
    return word == "decltype" || word == "noexcept" || word == "alignas" || word == "sizeof" ||
           word == "requires" || word == "explicit" || word == "static_assert";
}

[[nodiscard]] std::string append_doc(std::string existing, std::string_view addition) {
    if (addition.empty()) {
        return existing;
    }
    if (!existing.empty()) {
        existing += "\n\n";
    }
    existing += addition;
    return existing;
}

// --- Safe Markdown helpers -------------------------------------------------

[[nodiscard]] bool is_safe_link_url(std::string_view url) noexcept {
    if (url.empty()) {
        return false;
    }
    if (url.starts_with("http://") || url.starts_with("https://") || url.starts_with("#") ||
        url.starts_with("/") || url.starts_with("./") || url.starts_with("../")) {
        return true;
    }
    // Relative path with no scheme (`:` before first `/`) is safe; blocks `javascript:`, `data:`,
    // etc.
    for (const char c : url) {
        if (c == '/') {
            return true;
        }
        if (c == ':') {
            return false;
        }
    }
    return true;
}

[[nodiscard]] std::string render_inline_markdown(std::string_view text) {
    std::string out;
    out.reserve(text.size() + 16);
    std::size_t i = 0;
    while (i < text.size()) {
        if (text[i] == '`') {
            const auto close = text.find('`', i + 1);
            if (close != std::string_view::npos) {
                out += "<code>";
                out += html_escape(text.substr(i + 1, close - (i + 1)));
                out += "</code>";
                i = close + 1;
                continue;
            }
        }
        if (text[i] == '[') {
            const auto close_br = text.find(']', i + 1);
            if (close_br != std::string_view::npos && close_br + 1 < text.size() &&
                text[close_br + 1] == '(') {
                const auto close_par = text.find(')', close_br + 2);
                if (close_par != std::string_view::npos) {
                    const auto label = text.substr(i + 1, close_br - (i + 1));
                    const auto url =
                        trim_ascii(text.substr(close_br + 2, close_par - (close_br + 2)));
                    if (is_safe_link_url(url)) {
                        out += "<a href=\"";
                        out += html_escape(url);
                        out += "\">";
                        out += html_escape(label);
                        out += "</a>";
                    } else {
                        out += html_escape(label);
                    }
                    i = close_par + 1;
                    continue;
                }
            }
        }
        out += html_escape(text.substr(i, 1));
        ++i;
    }
    return out;
}

// --- Static HTML/CSS/JS templates ------------------------------------------

[[nodiscard]] std::string_view embedded_css() noexcept {
    return R"CSS(:root {
  --bg: #ffffff;
  --fg: #1f2328;
  --muted: #59636e;
  --sidebar-bg: #f6f8fa;
  --border: #d0d7de;
  --code-bg: #f3f4f6;
  --accent: #0969da;
  --badge-bg: #ddf4ff;
  --badge-fg: #0550ae;
}
@media (prefers-color-scheme: dark) {
  :root {
    --bg: #0d1117;
    --fg: #e6edf3;
    --muted: #8b949e;
    --sidebar-bg: #161b22;
    --border: #30363d;
    --code-bg: #1f242c;
    --accent: #58a6ff;
    --badge-bg: #1f2d3d;
    --badge-fg: #79c0ff;
  }
}
* { box-sizing: border-box; }
body {
  margin: 0;
  font-family: -apple-system, BlinkMacSystemFont, "Segoe UI", Roboto, sans-serif;
  background: var(--bg);
  color: var(--fg);
  line-height: 1.55;
  display: flex;
  min-height: 100vh;
}
aside.sidebar {
  width: 270px;
  flex-shrink: 0;
  background: var(--sidebar-bg);
  border-right: 1px solid var(--border);
  padding: 1.25rem 1rem;
  overflow-y: auto;
}
aside.sidebar h2 {
  font-size: 1rem;
  margin: 0 0 0.75rem 0;
}
aside.sidebar h3 {
  font-size: 0.8rem;
  text-transform: uppercase;
  letter-spacing: 0.04em;
  color: var(--muted);
  margin: 1rem 0 0.35rem 0;
}
aside.sidebar ul {
  list-style: none;
  padding: 0;
  margin: 0;
}
aside.sidebar li {
  margin: 0.2rem 0;
}
aside.sidebar a {
  color: var(--accent);
  text-decoration: none;
  font-size: 0.92rem;
}
aside.sidebar a:hover { text-decoration: underline; }
main {
  flex: 1;
  max-width: 960px;
  padding: 2rem 2.5rem;
}
a { color: var(--accent); }
pre {
  background: var(--code-bg);
  border: 1px solid var(--border);
  border-radius: 6px;
  padding: 0.75rem 1rem;
  overflow-x: auto;
}
code {
  font-family: ui-monospace, SFMono-Regular, Menlo, Consolas, monospace;
  font-size: 0.9em;
  background: var(--code-bg);
  padding: 0.1em 0.3em;
  border-radius: 4px;
}
pre code { background: transparent; padding: 0; }
.item-card {
  border-top: 1px solid var(--border);
  padding: 1rem 0;
}
.badge {
  display: inline-block;
  font-size: 0.75rem;
  font-weight: 600;
  padding: 0.1rem 0.45rem;
  border-radius: 999px;
  background: var(--badge-bg);
  color: var(--badge-fg);
  margin-right: 0.5rem;
}
.meta { color: var(--muted); font-size: 0.9rem; }
#search-box {
  width: 100%;
  padding: 0.5rem 0.75rem;
  border: 1px solid var(--border);
  border-radius: 6px;
  background: var(--bg);
  color: var(--fg);
  margin-bottom: 1rem;
}
#search-results { list-style: none; padding: 0; }
#search-results li { padding: 0.4rem 0; border-bottom: 1px solid var(--border); }
)CSS";
}

[[nodiscard]] std::string make_anchor_id(const DocItem& item, std::size_t idx) {
    std::string id = std::format("{}-{}-{}", doc_item_kind_name(item.kind), item.name, idx);
    for (char& c : id) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '-' || c == '_';
        if (!ok) {
            c = '_';
        }
    }
    return id;
}

[[nodiscard]] std::string first_summary_line(std::string_view doc_comment) {
    const auto nl = doc_comment.find('\n');
    const auto first = (nl == std::string_view::npos) ? doc_comment : doc_comment.substr(0, nl);
    return std::string(trim_ascii(first));
}

[[nodiscard]] std::string render_sidebar(std::span<const PackageDocInput> packages,
                                         std::string_view active_module) {
    std::string out = "<aside class=\"sidebar\">\n";
    out += "<h2><a href=\"index.html\">Argo Documentation</a></h2>\n";
    for (const auto& pkg : packages) {
        out += std::format("<h3>{}</h3>\n<ul>\n", html_escape(pkg.package_name));
        for (const auto& mod : pkg.modules) {
            const std::string fname = sanitize_module_filename(mod.module_name);
            if (mod.module_name == active_module) {
                out += std::format("<li><strong><a href=\"{}\">{}</a></strong></li>\n",
                                   html_escape(fname), html_escape(mod.module_name));
            } else {
                out += std::format("<li><a href=\"{}\">{}</a></li>\n", html_escape(fname),
                                   html_escape(mod.module_name));
            }
        }
        out += "</ul>\n";
    }
    out += "</aside>\n";
    return out;
}

[[nodiscard]] std::string
render_module_page(const PackageDocInput& pkg, const ModuleDoc& mod,
                   std::span<const PackageDocInput> all_packages,
                   const std::map<std::string, std::string, std::less<>>& module_links) {
    std::string html;
    html += "<!DOCTYPE html>\n<html lang=\"en\">\n<head>\n<meta charset=\"utf-8\">\n";
    html += std::format("<title>{} — {} docs</title>\n", html_escape(mod.module_name),
                        html_escape(pkg.package_name));
    html += "<style>\n";
    html += embedded_css();
    html += "</style>\n</head>\n<body>\n";
    html += render_sidebar(all_packages, mod.module_name);
    html += "<main>\n";
    html += std::format("<h1>Module <code>{}</code></h1>\n", html_escape(mod.module_name));
    html += std::format("<p class=\"meta\">Package: <strong>{}</strong>",
                        html_escape(pkg.package_name));
    if (!pkg.version.empty()) {
        html += std::format(" ({})", html_escape(pkg.version));
    }
    if (!mod.rel_path.empty()) {
        html += std::format(" &middot; Source: <code>{}</code>", html_escape(mod.rel_path));
    }
    html += "</p>\n";

    if (!mod.overview.empty()) {
        html += "<section class=\"overview\">\n";
        html += render_markdown_safe(mod.overview);
        html += "</section>\n";
    }

    if (!mod.imports.empty()) {
        html += "<h2>Imports</h2>\n<ul>\n";
        for (const auto& imp : mod.imports) {
            if (const auto it = module_links.find(imp); it != module_links.end()) {
                html += std::format("<li><a href=\"{}\"><code>{}</code></a></li>\n",
                                    html_escape(it->second), html_escape(imp));
            } else {
                html += std::format("<li><code>{}</code></li>\n", html_escape(imp));
            }
        }
        html += "</ul>\n";
    }

    if (!mod.reexports.empty()) {
        html += "<h2>Re-exports</h2>\n<ul>\n";
        for (const auto& reexp : mod.reexports) {
            if (const auto it = module_links.find(reexp); it != module_links.end()) {
                html += std::format(
                    "<li><code>export import </code><a href=\"{}\"><code>{}</code></a></li>\n",
                    html_escape(it->second), html_escape(reexp));
            } else {
                html += std::format("<li><code>export import {}</code></li>\n", html_escape(reexp));
            }
        }
        html += "</ul>\n";
    }

    if (!mod.items.empty()) {
        html += "<h2>Exported Declarations</h2>\n";
        for (std::size_t idx = 0; idx < mod.items.size(); ++idx) {
            const auto& item = mod.items[idx];
            if (item.kind == DocItemKind::ReExport) {
                continue;
            }
            const std::string anchor = make_anchor_id(item, idx);
            html += std::format("<article class=\"item-card\" id=\"{}\">\n", html_escape(anchor));
            html += std::format("<h3><span class=\"badge\">{}</span><code>{}</code></h3>\n",
                                html_escape(doc_item_kind_name(item.kind)),
                                html_escape(item.qualified.empty() ? item.name : item.qualified));
            html += std::format("<pre><code>{}</code></pre>\n", html_escape(item.signature));
            if (!item.doc_comment.empty()) {
                html += render_markdown_safe(item.doc_comment);
            }
            html += "</article>\n";
        }
    }

    html += "</main>\n</body>\n</html>\n";
    return html;
}

[[nodiscard]] std::string render_index_page(std::span<const PackageDocInput> packages) {
    std::string html;
    html += "<!DOCTYPE html>\n<html lang=\"en\">\n<head>\n<meta charset=\"utf-8\">\n";
    html += "<title>Argo Documentation Index</title>\n<style>\n";
    html += embedded_css();
    html += "</style>\n</head>\n<body>\n";
    html += render_sidebar(packages, {});
    html += "<main>\n<h1>Documentation Index</h1>\n";
    html +=
        "<input id=\"search-box\" type=\"search\" placeholder=\"Filter modules and symbols...\">\n";
    html += "<ul id=\"search-results\"></ul>\n";

    for (const auto& pkg : packages) {
        html += std::format("<section>\n<h2>{}", html_escape(pkg.package_name));
        if (!pkg.version.empty()) {
            html += std::format(" <span class=\"meta\">{}</span>", html_escape(pkg.version));
        }
        html += "</h2>\n";
        if (!pkg.description.empty()) {
            html += render_markdown_safe(pkg.description);
        }
        html += "<ul>\n";
        for (const auto& mod : pkg.modules) {
            const std::string fname = sanitize_module_filename(mod.module_name);
            html += std::format("<li><a href=\"{}\"><code>{}</code></a>", html_escape(fname),
                                html_escape(mod.module_name));
            const std::string summary = first_summary_line(mod.overview);
            if (!summary.empty()) {
                html += std::format(" &mdash; {}", html_escape(summary));
            }
            html += "</li>\n";
        }
        html += "</ul>\n</section>\n";
    }

    html += R"JS(<script>
(function() {
  var box = document.getElementById('search-box');
  var list = document.getElementById('search-results');
  var index = null;
  function esc(s) {
    return s.replace(/&/g,'&amp;').replace(/</g,'&lt;').replace(/>/g,'&gt;').replace(/"/g,'&quot;');
  }
  function render(q) {
    list.innerHTML = '';
    if (!q || !index) return;
    var ql = q.toLowerCase();
    var hits = index.filter(function(e) {
      return (e.name && e.name.toLowerCase().indexOf(ql) !== -1) ||
             (e.module && e.module.toLowerCase().indexOf(ql) !== -1) ||
             (e.qualified && e.qualified.toLowerCase().indexOf(ql) !== -1);
    }).slice(0, 30);
    for (var i = 0; i < hits.length; ++i) {
      var h = hits[i];
      var li = document.createElement('li');
      li.innerHTML = '<span class="badge">' + esc(h.kind) + '</span>' +
        '<a href="' + esc(h.url) + '"><code>' + esc(h.qualified || h.name) + '</code></a>' +
        ' <span class="meta">(' + esc(h.module) + ')</span>';
      list.appendChild(li);
    }
  }
  box.addEventListener('input', function() {
    var q = box.value.trim();
    if (!q) { list.innerHTML = ''; return; }
    if (index === null) {
      fetch('search-index.json').then(function(r){ return r.json(); }).then(function(d){
        index = d; render(q);
      }).catch(function(){});
    } else {
      render(q);
    }
  });
})();
</script>
)JS";
    html += "</main>\n</body>\n</html>\n";
    return html;
}

} // namespace

// ---------------------------------------------------------------------------
// Public API implementations
// ---------------------------------------------------------------------------

std::string_view doc_item_kind_name(DocItemKind kind) noexcept {
    switch (kind) {
    case DocItemKind::ReExport:
        return "reexport";
    case DocItemKind::Namespace:
        return "namespace";
    case DocItemKind::Concept:
        return "concept";
    case DocItemKind::Struct:
        return "struct";
    case DocItemKind::Class:
        return "class";
    case DocItemKind::Enum:
        return "enum";
    case DocItemKind::TypeAlias:
        return "type";
    case DocItemKind::Function:
        return "fn";
    case DocItemKind::Constant:
        return "const";
    }
    return "item";
}

std::string html_escape(std::string_view text) {
    std::string out;
    out.reserve(text.size() + 8);
    for (const char ch : text) {
        switch (ch) {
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
            out.push_back(ch);
            break;
        }
    }
    return out;
}

std::string render_markdown_safe(std::string_view markdown) {
    enum class BlockState { None, Paragraph, CodeFence, BulletList };
    BlockState state = BlockState::None;
    std::string out;
    std::size_t pos = 0;

    const auto close_block = [&]() {
        if (state == BlockState::Paragraph) {
            out += "</p>\n";
        } else if (state == BlockState::BulletList) {
            out += "</ul>\n";
        } else if (state == BlockState::CodeFence) {
            out += "</code></pre>\n";
        }
        state = BlockState::None;
    };

    while (pos <= markdown.size()) {
        const auto nl = markdown.find('\n', pos);
        std::string_view line =
            (nl == std::string_view::npos) ? markdown.substr(pos) : markdown.substr(pos, nl - pos);
        while (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }

        const std::string_view trimmed = trim_horiz(line);
        if (state == BlockState::CodeFence) {
            if (trimmed.starts_with("```")) {
                close_block();
            } else {
                out += html_escape(line);
                out.push_back('\n');
            }
        } else if (trimmed.starts_with("```")) {
            close_block();
            out += "<pre><code>";
            state = BlockState::CodeFence;
        } else if (trimmed.empty()) {
            close_block();
        } else if (trimmed.starts_with("### ")) {
            close_block();
            out += std::format("<h4>{}</h4>\n", render_inline_markdown(trimmed.substr(4)));
        } else if (trimmed.starts_with("## ")) {
            close_block();
            out += std::format("<h3>{}</h3>\n", render_inline_markdown(trimmed.substr(3)));
        } else if (trimmed.starts_with("# ")) {
            close_block();
            out += std::format("<h2>{}</h2>\n", render_inline_markdown(trimmed.substr(2)));
        } else if (trimmed.starts_with("- ") || trimmed.starts_with("* ")) {
            if (state != BlockState::BulletList) {
                close_block();
                out += "<ul>\n";
                state = BlockState::BulletList;
            }
            out += std::format("<li>{}</li>\n", render_inline_markdown(trimmed.substr(2)));
        } else {
            if (state != BlockState::Paragraph) {
                close_block();
                out += "<p>";
                state = BlockState::Paragraph;
            } else {
                out.push_back(' ');
            }
            out += render_inline_markdown(trimmed);
        }

        if (nl == std::string_view::npos) {
            break;
        }
        pos = nl + 1;
    }

    close_block();
    return out;
}

std::string sanitize_module_filename(std::string_view module_name) {
    std::string out;
    out.reserve(module_name.size() + 8);
    for (const char c : module_name) {
        if (c == ':') {
            out += "--";
        } else if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                   c == '.' || c == '_' || c == '-') {
            out.push_back(c);
        } else {
            out.push_back('_');
        }
    }
    // Neutralize any `..` segments to prevent path traversal.
    for (auto dd = out.find(".."); dd != std::string::npos; dd = out.find("..")) {
        out.replace(dd, 2, "__");
    }
    if (out.empty()) {
        out = "unnamed";
    }
    out += ".html";
    return out;
}

ModuleDoc extract_module_docs(std::string_view source_text, std::string_view rel_path) {
    ModuleDoc doc;
    doc.rel_path = std::string(rel_path);

    const auto scanned = argo::scanner::scan_module_deps(source_text);
    doc.imports = scanned.imports;
    if (scanned.exported_module.has_value()) {
        doc.module_name = *scanned.exported_module;
    }

    const std::vector<Tok> tokens = lex_source(source_text);
    const std::span<const Tok> toks(tokens);

    std::vector<ScopeFrame> scopes;
    int brace_depth = 0;
    std::string pending_doc;
    bool in_global_fragment = false;

    std::size_t i = 0;
    while (i < toks.size()) {
        const Tok& tok = toks[i];

        if (tok.kind == TokKind::ModuleDoc) {
            doc.overview = append_doc(std::move(doc.overview), tok.text);
            ++i;
            continue;
        }
        if (tok.kind == TokKind::ItemDoc) {
            pending_doc = append_doc(std::move(pending_doc), tok.text);
            ++i;
            continue;
        }
        if (tok.kind == TokKind::BlankLine) {
            pending_doc.clear();
            ++i;
            continue;
        }

        // Closing brace of an enclosing namespace / export group
        if (tok.text == "}") {
            if (!scopes.empty() && scopes.back().open_depth == brace_depth) {
                scopes.pop_back();
            }
            if (brace_depth > 0) {
                --brace_depth;
            }
            pending_doc.clear();
            ++i;
            continue;
        }

        // Stray semicolon
        if (tok.text == ";") {
            pending_doc.clear();
            ++i;
            continue;
        }

        // Private module fragment `module : private ;` terminates public extraction.
        if (brace_depth == 0 && tok.text == "module") {
            if (i + 1 < toks.size() && toks[i + 1].text == ";") {
                in_global_fragment = true;
                pending_doc.clear();
                i += 2;
                continue;
            }
            if (i + 2 < toks.size() && toks[i + 1].text == ":" && toks[i + 2].text == "private") {
                break;
            }
            skip_statement(toks, i);
            pending_doc.clear();
            continue;
        }

        // Check leading `export`
        const std::size_t decl_start = i;
        const std::size_t decl_line = tok.line;
        bool has_export = false;
        if (tok.text == "export") {
            has_export = true;
            ++i;
            while (i < toks.size() && is_doc_or_blank(toks[i])) {
                ++i;
            }
            if (i >= toks.size()) {
                break;
            }
        }

        // `export module <name>;`
        if (has_export && toks[i].text == "module") {
            in_global_fragment = false;
            ++i;
            std::string mod_name;
            while (i < toks.size() && toks[i].text != ";") {
                if (!is_doc_or_blank(toks[i])) {
                    mod_name += toks[i].text;
                }
                ++i;
            }
            if (i < toks.size() && toks[i].text == ";") {
                ++i;
            }
            if (doc.module_name.empty() && !mod_name.empty()) {
                doc.module_name = std::move(mod_name);
            }
            if (!pending_doc.empty()) {
                doc.overview = append_doc(std::move(doc.overview), pending_doc);
                pending_doc.clear();
            }
            continue;
        }

        // Skip anything inside the global module fragment before `export module`.
        if (in_global_fragment) {
            skip_statement(toks, i);
            pending_doc.clear();
            continue;
        }

        // `[export] import <mod>;`
        if (toks[i].text == "import") {
            ++i;
            std::string mod_name;
            while (i < toks.size() && toks[i].text != ";") {
                if (!is_doc_or_blank(toks[i])) {
                    mod_name += toks[i].text;
                }
                ++i;
            }
            if (i < toks.size() && toks[i].text == ";") {
                ++i;
            }
            if (has_export && !mod_name.empty()) {
                doc.reexports.push_back(mod_name);
                doc.items.push_back(DocItem{
                    .kind = DocItemKind::ReExport,
                    .name = mod_name,
                    .qualified = mod_name,
                    .signature = std::format("export import {};", mod_name),
                    .doc_comment = std::move(pending_doc),
                    .line = decl_line,
                });
            }
            pending_doc.clear();
            continue;
        }

        // `export { ... }`
        if (has_export && toks[i].text == "{") {
            ++brace_depth;
            scopes.push_back(ScopeFrame{ScopeKind::ExportGroup, {}, brace_depth});
            ++i;
            pending_doc.clear();
            continue;
        }

        // `[export] [inline] namespace ...`
        {
            std::size_t k = i;
            if (k < toks.size() && toks[k].text == "inline") {
                ++k;
            }
            if (k < toks.size() && toks[k].text == "namespace") {
                ++k;
                std::string ns_name;
                while (k < toks.size() && toks[k].text != "{" && toks[k].text != "=" &&
                       toks[k].text != ";") {
                    if (!is_doc_or_blank(toks[k])) {
                        ns_name += toks[k].text;
                    }
                    ++k;
                }
                if (k < toks.size() && toks[k].text == "{") {
                    const bool exported_ns = has_export || in_export_scope(scopes);
                    if (exported_ns && !ns_name.empty()) {
                        const std::string parent_prefix = current_ns_prefix(scopes);
                        doc.items.push_back(DocItem{
                            .kind = DocItemKind::Namespace,
                            .name = ns_name,
                            .qualified = qualify_name(parent_prefix, ns_name),
                            .signature = format_tokens(toks, decl_start, k),
                            .doc_comment = std::move(pending_doc),
                            .line = decl_line,
                        });
                    }
                    ++brace_depth;
                    scopes.push_back(ScopeFrame{
                        has_export ? ScopeKind::ExportNamespace : ScopeKind::NormalNamespace,
                        std::move(ns_name),
                        brace_depth,
                    });
                    i = k + 1;
                    pending_doc.clear();
                    continue;
                }
                // Namespace alias (`namespace foo = bar;`)
                i = k;
                skip_statement(toks, i);
                pending_doc.clear();
                continue;
            }
        }

        // `[export] extern "C" { ... }`
        if (toks[i].text == "extern" && i + 2 < toks.size() &&
            toks[i + 1].kind == TokKind::StringLit && toks[i + 2].text == "{") {
            ++brace_depth;
            scopes.push_back(ScopeFrame{
                has_export ? ScopeKind::ExportGroup : ScopeKind::NormalNamespace,
                {},
                brace_depth,
            });
            i += 3;
            pending_doc.clear();
            continue;
        }

        const bool exported = has_export || in_export_scope(scopes);
        if (!exported) {
            skip_statement(toks, i);
            pending_doc.clear();
            continue;
        }

        // --- Parse an exported declaration ---
        std::size_t scan = i;

        // Skip optional `template < ... >` and leading `requires ...`
        while (scan < toks.size() && toks[scan].text == "template") {
            ++scan;
            while (scan < toks.size() && is_doc_or_blank(toks[scan])) {
                ++scan;
            }
            if (scan < toks.size() && toks[scan].text == "<") {
                skip_template_header(toks, scan);
            }
            while (scan < toks.size() && is_doc_or_blank(toks[scan])) {
                ++scan;
            }
            if (scan < toks.size() && toks[scan].text == "requires") {
                ++scan;
                int p = 0;
                while (scan < toks.size()) {
                    const auto& t = toks[scan].text;
                    if (t == "(") {
                        ++p;
                    } else if (t == ")" && p > 0) {
                        --p;
                    } else if (p == 0 &&
                               (t == "struct" || t == "class" || t == "enum" || t == "using" ||
                                t == "concept" || t == "[" || t == "void" || t == "auto" ||
                                t == "bool" || is_decl_specifier(t))) {
                        break;
                    }
                    ++scan;
                }
            }
        }

        skip_attributes(toks, scan);
        while (scan < toks.size() && is_decl_specifier(toks[scan].text)) {
            ++scan;
            skip_attributes(toks, scan);
        }

        if (scan >= toks.size()) {
            break;
        }

        const std::string ns_prefix = current_ns_prefix(scopes);
        const std::string_view kw = toks[scan].text;

        // 1. `concept Name = ...;`
        if (kw == "concept") {
            ++scan;
            std::string name;
            if (scan < toks.size() && toks[scan].kind == TokKind::Ident) {
                name = toks[scan].text;
            }
            skip_statement(toks, scan);
            if (!name.empty()) {
                doc.items.push_back(DocItem{
                    .kind = DocItemKind::Concept,
                    .name = name,
                    .qualified = qualify_name(ns_prefix, name),
                    .signature = format_tokens(toks, decl_start, scan),
                    .doc_comment = std::move(pending_doc),
                    .line = decl_line,
                });
            }
            i = scan;
            pending_doc.clear();
            continue;
        }

        // 2. `enum [class|struct] Name [: underlying] { ... };`
        if (kw == "enum") {
            std::size_t k = scan + 1;
            if (k < toks.size() && (toks[k].text == "class" || toks[k].text == "struct")) {
                ++k;
            }
            skip_attributes(toks, k);
            std::string name;
            if (k < toks.size() && toks[k].kind == TokKind::Ident) {
                name = toks[k].text;
                ++k;
            }
            while (k < toks.size() && toks[k].text != "{" && toks[k].text != ";") {
                ++k;
            }
            const std::size_t sig_end = k;
            if (k < toks.size() && toks[k].text == "{") {
                skip_balanced(toks, k, "{", "}");
            }
            if (k < toks.size() && toks[k].text == ";") {
                ++k;
            }
            if (!name.empty()) {
                doc.items.push_back(DocItem{
                    .kind = DocItemKind::Enum,
                    .name = name,
                    .qualified = qualify_name(ns_prefix, name),
                    .signature = format_tokens(toks, decl_start, sig_end),
                    .doc_comment = std::move(pending_doc),
                    .line = decl_line,
                });
            }
            i = k;
            pending_doc.clear();
            continue;
        }

        // 3. `struct` / `class` declaration (distinguished from elaborated return types)
        if (kw == "struct" || kw == "class") {
            const DocItemKind kind = (kw == "class") ? DocItemKind::Class : DocItemKind::Struct;
            std::size_t k = scan + 1;
            skip_attributes(toks, k);
            std::string name;
            if (k < toks.size() && toks[k].kind == TokKind::Ident) {
                name = toks[k].text;
                ++k;
            }
            // Handle template specialization `struct Foo<T> ...`
            if (k < toks.size() && toks[k].text == "<") {
                skip_template_header(toks, k);
            }
            const bool is_type_decl = !name.empty() && k < toks.size() &&
                                      (toks[k].text == "{" || toks[k].text == ";" ||
                                       toks[k].text == ":" || toks[k].text == "final");
            if (is_type_decl) {
                while (k < toks.size() && toks[k].text != "{" && toks[k].text != ";") {
                    ++k;
                }
                const std::size_t sig_end = k;
                if (k < toks.size() && toks[k].text == "{") {
                    skip_balanced(toks, k, "{", "}");
                }
                if (k < toks.size() && toks[k].text == ";") {
                    ++k;
                }
                doc.items.push_back(DocItem{
                    .kind = kind,
                    .name = name,
                    .qualified = qualify_name(ns_prefix, name),
                    .signature = format_tokens(toks, decl_start, sig_end),
                    .doc_comment = std::move(pending_doc),
                    .line = decl_line,
                });
                i = k;
                pending_doc.clear();
                continue;
            }
        }

        // 4. `using Name = ...;`
        if (kw == "using") {
            std::size_t k = scan + 1;
            if (k < toks.size() && toks[k].text == "namespace") {
                skip_statement(toks, k);
                i = k;
                pending_doc.clear();
                continue;
            }
            std::string name;
            if (k < toks.size() && toks[k].kind == TokKind::Ident) {
                name = toks[k].text;
                ++k;
            }
            skip_attributes(toks, k);
            const bool is_alias = (k < toks.size() && toks[k].text == "=");
            skip_statement(toks, k);
            if (is_alias && !name.empty()) {
                doc.items.push_back(DocItem{
                    .kind = DocItemKind::TypeAlias,
                    .name = name,
                    .qualified = qualify_name(ns_prefix, name),
                    .signature = format_tokens(toks, decl_start, k),
                    .doc_comment = std::move(pending_doc),
                    .line = decl_line,
                });
            }
            i = k;
            pending_doc.clear();
            continue;
        }

        // 5. Function or Constant declaration
        {
            std::size_t k = scan;
            std::optional<std::size_t> param_open_idx;
            std::string fn_name;
            std::string var_name;
            bool hit_equals_before_paren = false;
            int angle = 0;

            while (k < toks.size()) {
                const auto& t = toks[k];
                if (is_doc_or_blank(t)) {
                    ++k;
                    continue;
                }
                if (t.text == "[") {
                    skip_balanced(toks, k, "[", "]");
                    continue;
                }
                if (t.text == "operator" && angle == 0 && !hit_equals_before_paren) {
                    std::string op_name = "operator";
                    ++k;
                    while (k < toks.size() && toks[k].text != "(" && toks[k].text != ";") {
                        if (!is_doc_or_blank(toks[k])) {
                            op_name += toks[k].text;
                        }
                        ++k;
                    }
                    if (k < toks.size() && toks[k].text == "(") {
                        // Handle `operator()(...)`
                        if (op_name == "operator" && k + 1 < toks.size() &&
                            toks[k + 1].text == ")") {
                            op_name = "operator()";
                            k += 2;
                        }
                        if (k < toks.size() && toks[k].text == "(") {
                            fn_name = std::move(op_name);
                            param_open_idx = k;
                            break;
                        }
                    }
                    break;
                }
                if (t.text == "<") {
                    ++angle;
                    ++k;
                    continue;
                }
                if (t.text == ">" && angle > 0) {
                    --angle;
                    ++k;
                    continue;
                }
                if (angle == 0) {
                    if (t.text == "(") {
                        if (!hit_equals_before_paren && !var_name.empty() &&
                            !is_paren_keyword(var_name)) {
                            fn_name = var_name;
                            param_open_idx = k;
                            break;
                        }
                        skip_balanced(toks, k, "(", ")");
                        continue;
                    }
                    if (t.text == "=") {
                        hit_equals_before_paren = true;
                        break;
                    }
                    if (t.text == "{" || t.text == ";" || t.text == "}") {
                        break;
                    }
                    if (t.kind == TokKind::Ident) {
                        var_name = t.text;
                    }
                }
                ++k;
            }

            if (param_open_idx.has_value()) {
                k = *param_open_idx;
                skip_balanced(toks, k, "(", ")");
                // Advance past trailing qualifiers/return type/requires until `{` or `;`.
                int paren = 0;
                int bracket = 0;
                while (k < toks.size()) {
                    const auto& t = toks[k].text;
                    if (t == "(") {
                        ++paren;
                        ++k;
                    } else if (t == ")") {
                        if (paren > 0) {
                            --paren;
                        }
                        ++k;
                    } else if (t == "[") {
                        ++bracket;
                        ++k;
                    } else if (t == "]") {
                        if (bracket > 0) {
                            --bracket;
                        }
                        ++k;
                    } else if (paren == 0 && bracket == 0 && (t == "{" || t == ";" || t == "}")) {
                        break;
                    } else {
                        ++k;
                    }
                }
                const std::size_t sig_end = k;
                if (k < toks.size() && toks[k].text == "{") {
                    skip_balanced(toks, k, "{", "}");
                } else if (k < toks.size() && toks[k].text == ";") {
                    ++k;
                }
                doc.items.push_back(DocItem{
                    .kind = DocItemKind::Function,
                    .name = fn_name,
                    .qualified = qualify_name(ns_prefix, fn_name),
                    .signature = format_tokens(toks, decl_start, sig_end),
                    .doc_comment = std::move(pending_doc),
                    .line = decl_line,
                });
                i = k;
                pending_doc.clear();
                continue;
            }

            // Variable / Constant declaration
            skip_statement(toks, k);
            if (!var_name.empty() && var_name != "static_assert") {
                doc.items.push_back(DocItem{
                    .kind = DocItemKind::Constant,
                    .name = var_name,
                    .qualified = qualify_name(ns_prefix, var_name),
                    .signature = format_tokens(toks, decl_start, k),
                    .doc_comment = std::move(pending_doc),
                    .line = decl_line,
                });
            }
            i = k;
            pending_doc.clear();
        }
    }

    return doc;
}

std::expected<ModuleDoc, std::string>
extract_module_docs_from_file(const std::filesystem::path& file_path,
                              const std::filesystem::path& base_dir) {
    auto text = argo::fs::read_text_file(file_path);
    if (!text) {
        return std::unexpected(text.error());
    }
    std::string rel;
    if (!base_dir.empty()) {
        std::error_code ec;
        const auto r = std::filesystem::relative(file_path, base_dir, ec);
        rel = ec ? file_path.string() : r.generic_string();
    } else {
        rel = file_path.generic_string();
    }
    return extract_module_docs(*text, rel);
}

std::expected<DocGenSummary, std::string> generate_docs(std::span<const PackageDocInput> packages,
                                                        const std::filesystem::path& out_dir) {
    if (auto mk = argo::fs::create_directories(out_dir); !mk) {
        return std::unexpected(mk.error());
    }

    // Build cross-link table of all documented modules -> HTML filenames.
    std::map<std::string, std::string, std::less<>> module_links;
    for (const auto& pkg : packages) {
        for (const auto& mod : pkg.modules) {
            if (!mod.module_name.empty()) {
                module_links.emplace(mod.module_name, sanitize_module_filename(mod.module_name));
            }
        }
    }

    struct SearchRecord {
        std::string package;
        std::string module_name;
        std::string kind;
        std::string name;
        std::string qualified;
        std::string signature;
        std::string url;
        std::string summary;
    };

    std::vector<SearchRecord> search_records;
    DocGenSummary summary;
    summary.index_html = out_dir / "index.html";
    summary.search_index_json = out_dir / "search-index.json";

    // Write `index.html` atomically.
    const std::string index_content = render_index_page(packages);
    if (auto w = argo::fs::write_text_file_atomic(summary.index_html, index_content); !w) {
        return std::unexpected(w.error());
    }
    summary.generated_files.push_back(summary.index_html);

    // Write each module page atomically and collect search-index entries.
    for (const auto& pkg : packages) {
        for (const auto& mod : pkg.modules) {
            if (mod.module_name.empty()) {
                continue;
            }
            const std::string fname = sanitize_module_filename(mod.module_name);
            const auto mod_path = out_dir / fname;
            const std::string page = render_module_page(pkg, mod, packages, module_links);
            if (auto w = argo::fs::write_text_file_atomic(mod_path, page); !w) {
                return std::unexpected(w.error());
            }
            summary.generated_files.push_back(mod_path);
            ++summary.module_count;

            search_records.push_back(SearchRecord{
                .package = pkg.package_name,
                .module_name = mod.module_name,
                .kind = "module",
                .name = mod.module_name,
                .qualified = mod.module_name,
                .signature = std::format("export module {};", mod.module_name),
                .url = fname,
                .summary = first_summary_line(mod.overview),
            });

            for (std::size_t idx = 0; idx < mod.items.size(); ++idx) {
                const auto& item = mod.items[idx];
                ++summary.item_count;
                const std::string anchor = make_anchor_id(item, idx);
                search_records.push_back(SearchRecord{
                    .package = pkg.package_name,
                    .module_name = mod.module_name,
                    .kind = std::string(doc_item_kind_name(item.kind)),
                    .name = item.name,
                    .qualified = item.qualified.empty() ? item.name : item.qualified,
                    .signature = item.signature,
                    .url = std::format("{}#{}", fname, anchor),
                    .summary = first_summary_line(item.doc_comment),
                });
            }
        }
    }

    // Sort search records deterministically.
    std::ranges::sort(search_records, [](const SearchRecord& a, const SearchRecord& b) {
        return std::tie(a.package, a.module_name, a.kind, a.name, a.url) <
               std::tie(b.package, b.module_name, b.kind, b.name, b.url);
    });

    argo::json::JsonValue::Array arr;
    arr.reserve(search_records.size());
    for (const auto& rec : search_records) {
        argo::json::JsonValue::Object obj;
        obj.emplace("package", rec.package);
        obj.emplace("module", rec.module_name);
        obj.emplace("kind", rec.kind);
        obj.emplace("name", rec.name);
        obj.emplace("qualified", rec.qualified);
        obj.emplace("signature", rec.signature);
        obj.emplace("url", rec.url);
        obj.emplace("summary", rec.summary);
        arr.emplace_back(std::move(obj));
    }
    const std::string json_text =
        argo::json::serialize_json(argo::json::JsonValue(std::move(arr)), true) + "\n";
    if (auto w = argo::fs::write_text_file_atomic(summary.search_index_json, json_text); !w) {
        return std::unexpected(w.error());
    }
    summary.generated_files.push_back(summary.search_index_json);

    return summary;
}

} // namespace argo::build::doc
