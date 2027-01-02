export module argo.scanner;

import std;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.scanner`)
// Fast built-in C++23 module dependency scanner.
// Extracts primary module interfaces (`export module X;`), module
// implementation units (`module X;`), interface & internal module partitions
// (`[export] module X:P;`), and module/partition imports (`[export] import Y;`
// / `[export] import :P;`), while skipping comments, string/raw-string/char
// literals, and `{ ... }` bodies, and detecting preprocessor conditionals
// (`#if`, `#ifdef`, `#ifndef`, `#elif`) before/around module/import statements.
// ---------------------------------------------------------------------------

export namespace argo::scanner {

struct ModuleDeps {
    // Set when the file declares `export module <name>;` (primary module
    // interface unit or interface module partition `<primary>:<part>`).
    std::optional<std::string> exported_module;

    // Set when the file declares `module <name>;` (module implementation unit
    // or internal module partition `<primary>:<part>`). Not set for global
    // module fragment (`module;`) or private module fragment (`module :private;`).
    std::optional<std::string> impl_module;

    // Deduplicated imported module names (including "std" if imported, and
    // resolved partition shorthands `<primary_module>:<part>`), preserved in
    // first-appearance order.
    std::vector<std::string> imports;

    // True iff the module declaration contains `:` (interface or internal partition).
    bool is_partition = false;

    // Primary module name (prefix before `:`, or full module name for non-partitions).
    std::string primary_module;

    // True when preprocessor conditionals (`#if`, `#ifdef`, `#ifndef`, `#elif`,
    // `#elifdef`, `#elifndef`) appear before/around module/import statements at
    // global scope outside comments and string literals.
    bool has_conditional_import = false;
};

// Scans C++23 source text and returns its declared and imported module names.
// Pure function: never throws, never touches the filesystem.
[[nodiscard]] ModuleDeps scan_module_deps(std::string_view source);

} // namespace argo::scanner

// ---------------------------------------------------------------------------
// Module-private lexer & statement parser
// ---------------------------------------------------------------------------

namespace argo::scanner {

enum class TokenKind {
    Ident,
    Dot,
    Colon,
    Semicolon,
    LBrace,
    RBrace,
    StringLit,
    PpCondStart,  // #if, #ifdef, #ifndef
    PpCondBranch, // #elif, #elifdef, #elifndef
    PpCondEnd,    // #endif
    Other,
};

struct Token {
    TokenKind kind = TokenKind::Other;
    std::string_view text;
};

struct ParsedModuleDecl {
    std::string full_name;
    std::string primary_module;
    bool is_partition = false;
};

[[nodiscard]] bool is_ident_start(char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

[[nodiscard]] bool is_ident_continue(char c) noexcept {
    return is_ident_start(c) || (c >= '0' && c <= '9');
}

[[nodiscard]] bool is_horiz_space(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\r' || c == '\v' || c == '\f';
}

// Consumes a backslash-newline line splice (`\\\n` or `\\\r\n`) at `i`.
[[nodiscard]] bool skip_line_splice(std::string_view src, std::size_t& i) noexcept {
    if (i + 1 < src.size() && src[i] == '\\' && src[i + 1] == '\n') {
        i += 2;
        return true;
    }
    if (i + 2 < src.size() && src[i] == '\\' && src[i + 1] == '\r' && src[i + 2] == '\n') {
        i += 3;
        return true;
    }
    return false;
}

// Advances `i` past a raw string literal (`R"..."`, `u8R"..."`, `uR"..."`,
// `UR"..."`, `LR"..."`) starting at `i` (returns true if consumed).
[[nodiscard]] bool skip_raw_string(std::string_view src, std::size_t& i) noexcept {
    std::size_t quote_pos = std::string_view::npos;
    if (i + 1 < src.size() && src[i] == 'R' && src[i + 1] == '"') {
        quote_pos = i + 1;
    } else if (i + 2 < src.size() && (src[i] == 'u' || src[i] == 'U' || src[i] == 'L') &&
               src[i + 1] == 'R' && src[i + 2] == '"') {
        quote_pos = i + 2;
    } else if (i + 3 < src.size() && src[i] == 'u' && src[i + 1] == '8' && src[i + 2] == 'R' &&
               src[i + 3] == '"') {
        quote_pos = i + 3;
    } else {
        return false;
    }

    const auto open_paren = src.find('(', quote_pos + 1);
    if (open_paren == std::string_view::npos) {
        return false;
    }
    const auto delim = src.substr(quote_pos + 1, open_paren - (quote_pos + 1));
    // Standard C++ raw string delimiters are at most 16 characters and cannot
    // contain whitespace, parentheses, or backslashes.
    constexpr std::size_t kMaxRawDelimLen = 16;
    if (delim.size() > kMaxRawDelimLen) {
        return false;
    }
    for (const char ch : delim) {
        if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' || ch == '\v' || ch == '\f' ||
            ch == '(' || ch == ')' || ch == '\\') {
            return false;
        }
    }

    std::array<char, kMaxRawDelimLen + 2> closing_buf{};
    closing_buf[0] = ')';
    for (std::size_t k = 0; k < delim.size(); ++k) {
        closing_buf[k + 1] = delim[k];
    }
    closing_buf[delim.size() + 1] = '"';
    const std::string_view closing(closing_buf.data(), delim.size() + 2);

    const auto end_pos = src.find(closing, open_paren + 1);
    i = (end_pos == std::string_view::npos) ? src.size() : (end_pos + closing.size());
    return true;
}

// Consumes a preprocessor directive starting at `#` (`src[i] == '#'`) through
// the end of its logical line (handling line splices, comments, and literals).
// Returns a token only for conditional directives (`#if`, `#ifdef`, `#ifndef`,
// `#elif`, `#elifdef`, `#elifndef`, `#endif`).
[[nodiscard]] std::optional<Token> lex_preprocessor_directive(std::string_view src,
                                                              std::size_t& i) noexcept {
    ++i; // consume '#'

    // Skip horizontal whitespace, line splices, and block comments before directive name.
    while (i < src.size()) {
        if (is_horiz_space(src[i])) {
            ++i;
            continue;
        }
        if (skip_line_splice(src, i)) {
            continue;
        }
        if (src[i] == '/' && i + 1 < src.size() && src[i + 1] == '*') {
            const auto end = src.find("*/", i + 2);
            i = (end == std::string_view::npos) ? src.size() : (end + 2);
            continue;
        }
        break;
    }

    std::string_view directive;
    if (i < src.size() && is_ident_start(src[i])) {
        const std::size_t start = i;
        ++i;
        while (i < src.size() && is_ident_continue(src[i])) {
            ++i;
        }
        directive = src.substr(start, i - start);
    }

    // Consume the remainder of the logical directive line.
    while (i < src.size()) {
        if (src[i] == '\n') {
            ++i;
            break;
        }
        if (skip_line_splice(src, i)) {
            continue;
        }
        if (src[i] == '/' && i + 1 < src.size() && src[i + 1] == '/') {
            i += 2;
            while (i < src.size()) {
                if (src[i] == '\n') {
                    ++i;
                    break;
                }
                if (skip_line_splice(src, i)) {
                    continue;
                }
                ++i;
            }
            break;
        }
        if (src[i] == '/' && i + 1 < src.size() && src[i + 1] == '*') {
            const auto end = src.find("*/", i + 2);
            i = (end == std::string_view::npos) ? src.size() : (end + 2);
            continue;
        }
        if (skip_raw_string(src, i)) {
            continue;
        }
        if (src[i] == '"' || src[i] == '\'') {
            const char quote = src[i];
            ++i;
            // Stop at unescaped newline so apostrophes in `#warning don't` never eat lines.
            while (i < src.size() && src[i] != '\n') {
                if (src[i] == '\\') {
                    if (skip_line_splice(src, i)) {
                        continue;
                    }
                    i += (i + 1 < src.size()) ? 2 : 1;
                    continue;
                }
                if (src[i] == quote) {
                    ++i;
                    break;
                }
                ++i;
            }
            continue;
        }
        ++i;
    }

    if (directive == "if" || directive == "ifdef" || directive == "ifndef") {
        return Token{TokenKind::PpCondStart, directive};
    }
    if (directive == "elif" || directive == "elifdef" || directive == "elifndef") {
        return Token{TokenKind::PpCondBranch, directive};
    }
    if (directive == "endif") {
        return Token{TokenKind::PpCondEnd, directive};
    }
    return std::nullopt;
}

// Tokenizes `src` into zero-copy `Token` slices while stripping comments,
// string/char literals, and non-conditional preprocessor directives.
[[nodiscard]] std::vector<Token> tokenize_source(std::string_view src) {
    std::vector<Token> tokens;
    std::size_t i = 0;
    bool at_line_start = true;

    while (i < src.size()) {
        const char c = src[i];

        // 1. Newlines & horizontal whitespace
        if (c == '\n') {
            at_line_start = true;
            ++i;
            continue;
        }
        if (is_horiz_space(c)) {
            ++i;
            continue;
        }

        // 2. Line comment `// ...` (respecting backslash-newline line splices)
        if (c == '/' && i + 1 < src.size() && src[i + 1] == '/') {
            i += 2;
            while (i < src.size()) {
                if (src[i] == '\n') {
                    ++i;
                    at_line_start = true;
                    break;
                }
                if (skip_line_splice(src, i)) {
                    continue;
                }
                ++i;
            }
            continue;
        }

        // 3. Block comment `/* ... */` (replaced by a space in translation phase 3,
        // so `at_line_start` is preserved unchanged).
        if (c == '/' && i + 1 < src.size() && src[i + 1] == '*') {
            const auto end = src.find("*/", i + 2);
            i = (end == std::string_view::npos) ? src.size() : (end + 2);
            continue;
        }

        // 4. Preprocessor directive at start of logical line
        if (c == '#' && at_line_start) {
            if (auto pp = lex_preprocessor_directive(src, i)) {
                tokens.push_back(*pp);
            }
            at_line_start = true;
            continue;
        }

        // 5. Raw string literal (`R"..."`, `u8R"..."`, `uR"..."`, `UR"..."`, `LR"..."`)
        if (skip_raw_string(src, i)) {
            tokens.push_back(Token{TokenKind::StringLit, {}});
            at_line_start = false;
            continue;
        }

        // 6. Numeric literal (consume digit separators like `1'000` so `'` is not a char literal)
        if (c >= '0' && c <= '9') {
            ++i;
            while (i < src.size() &&
                   (is_ident_continue(src[i]) || src[i] == '\'' || src[i] == '.')) {
                ++i;
            }
            tokens.push_back(Token{TokenKind::Other, {}});
            at_line_start = false;
            continue;
        }

        // 7. Normal string `"..."` or character literal `'...'`
        if (c == '"' || c == '\'') {
            const char quote = c;
            ++i;
            while (i < src.size()) {
                if (src[i] == '\\') {
                    i += (i + 1 < src.size()) ? 2 : 1;
                    continue;
                }
                if (src[i] == quote) {
                    ++i;
                    break;
                }
                ++i;
            }
            tokens.push_back(Token{TokenKind::StringLit, {}});
            at_line_start = false;
            continue;
        }

        // 8. Identifier / keyword
        if (is_ident_start(c)) {
            const std::size_t start = i;
            ++i;
            while (i < src.size() && is_ident_continue(src[i])) {
                ++i;
            }
            tokens.push_back(Token{TokenKind::Ident, src.substr(start, i - start)});
            at_line_start = false;
            continue;
        }

        // 9. Punctuation we care about
        switch (c) {
        case '.':
            tokens.push_back(Token{TokenKind::Dot, src.substr(i, 1)});
            break;
        case ':':
            tokens.push_back(Token{TokenKind::Colon, src.substr(i, 1)});
            break;
        case ';':
            tokens.push_back(Token{TokenKind::Semicolon, src.substr(i, 1)});
            break;
        case '{':
            tokens.push_back(Token{TokenKind::LBrace, src.substr(i, 1)});
            break;
        case '}':
            tokens.push_back(Token{TokenKind::RBrace, src.substr(i, 1)});
            break;
        default:
            tokens.push_back(Token{TokenKind::Other, src.substr(i, 1)});
            break;
        }
        at_line_start = false;
        ++i;
    }

    return tokens;
}

// Appends `name` to `imports` only if it is not already present.
void add_unique_import(std::vector<std::string>& imports, std::string name) {
    if (std::ranges::find(imports, name) == imports.end()) {
        imports.push_back(std::move(name));
    }
}

// Parses a dot-separated identifier sequence `ident(.ident)*` starting at `tokens[idx]`.
// On success, advances `idx` past the last identifier and returns the joined string.
[[nodiscard]] std::optional<std::string> parse_dotted_ident(std::span<const Token> tokens,
                                                            std::size_t& idx) {
    if (!(idx < tokens.size() && tokens[idx].kind == TokenKind::Ident)) {
        return std::nullopt;
    }
    std::string name(tokens[idx].text);
    std::size_t pos = idx + 1;
    while (pos + 1 < tokens.size() && tokens[pos].kind == TokenKind::Dot &&
           tokens[pos + 1].kind == TokenKind::Ident) {
        name.push_back('.');
        name += tokens[pos + 1].text;
        pos += 2;
    }
    idx = pos;
    return name;
}

// Parses a module declaration name `ident(.ident)*(:ident(.ident)*)? ;`
// starting at `tokens[idx]`.
// On success, advances `idx` to the `;` token and returns `ParsedModuleDecl`.
[[nodiscard]] std::optional<ParsedModuleDecl> parse_module_decl_name(std::span<const Token> tokens,
                                                                     std::size_t& idx) {
    std::size_t pos = idx;
    auto primary = parse_dotted_ident(tokens, pos);
    if (!primary) {
        return std::nullopt;
    }

    if (pos < tokens.size() && tokens[pos].kind == TokenKind::Colon) {
        ++pos;
        auto part = parse_dotted_ident(tokens, pos);
        if (!part || !(pos < tokens.size() && tokens[pos].kind == TokenKind::Semicolon)) {
            return std::nullopt;
        }
        std::string full = *primary;
        full.push_back(':');
        full += *part;
        idx = pos;
        return ParsedModuleDecl{std::move(full), std::move(*primary), true};
    }

    if (!(pos < tokens.size() && tokens[pos].kind == TokenKind::Semicolon)) {
        return std::nullopt;
    }
    idx = pos;
    std::string full = *primary;
    return ParsedModuleDecl{std::move(full), std::move(*primary), false};
}

// Parses an import target: either partition shorthand `:ident(.ident)* ;`
// (resolved to `<primary_module>:<part>`) or a full module/partition name
// `ident(.ident)*(:ident(.ident)*)? ;`.
// On success, advances `idx` to the `;` token and returns the resolved name.
[[nodiscard]] std::optional<std::string> parse_import_name(std::span<const Token> tokens,
                                                           std::size_t& idx,
                                                           std::string_view primary_module) {
    std::size_t pos = idx;
    if (pos < tokens.size() && tokens[pos].kind == TokenKind::Colon) {
        ++pos;
        auto part = parse_dotted_ident(tokens, pos);
        if (!part || !(pos < tokens.size() && tokens[pos].kind == TokenKind::Semicolon)) {
            return std::nullopt;
        }
        std::string resolved(primary_module);
        resolved.push_back(':');
        resolved += *part;
        idx = pos;
        return resolved;
    }

    if (auto decl = parse_module_decl_name(tokens, pos)) {
        idx = pos;
        return std::move(decl->full_name);
    }
    return std::nullopt;
}

// Skips a header-unit import (`<header>;` or `"header";`) starting at `idx`.
// On success, advances `idx` to the `;` token and returns true.
[[nodiscard]] bool skip_header_unit_import(std::span<const Token> tokens,
                                           std::size_t& idx) noexcept {
    if (idx >= tokens.size()) {
        return false;
    }
    if (tokens[idx].kind == TokenKind::StringLit) {
        if (idx + 1 < tokens.size() && tokens[idx + 1].kind == TokenKind::Semicolon) {
            idx = idx + 1;
            return true;
        }
        return false;
    }
    if (tokens[idx].kind == TokenKind::Other && tokens[idx].text == "<") {
        std::size_t pos = idx + 1;
        while (pos < tokens.size() && tokens[pos].kind != TokenKind::Semicolon &&
               tokens[pos].kind != TokenKind::LBrace && tokens[pos].kind != TokenKind::RBrace) {
            if (tokens[pos].kind == TokenKind::Other && tokens[pos].text == ">") {
                if (pos + 1 < tokens.size() && tokens[pos + 1].kind == TokenKind::Semicolon) {
                    idx = pos + 1;
                    return true;
                }
                return false;
            }
            ++pos;
        }
    }
    return false;
}

// ---------------------------------------------------------------------------
// Public `scan_module_deps` implementation
// ---------------------------------------------------------------------------

ModuleDeps scan_module_deps(std::string_view source) {
    const auto tokens = tokenize_source(source);
    ModuleDeps deps;
    int brace_depth = 0;
    int pp_cond_depth = 0;
    bool seen_non_directive_decl = false;
    bool seen_pp_cond_at_global = false;

    for (std::size_t i = 0; i < tokens.size(); ++i) {
        const Token& tok = tokens[i];

        if (tok.kind == TokenKind::LBrace) {
            if (brace_depth == 0) {
                seen_non_directive_decl = true;
            }
            ++brace_depth;
            continue;
        }
        if (tok.kind == TokenKind::RBrace) {
            if (brace_depth > 0) {
                --brace_depth;
            }
            continue;
        }
        if (brace_depth != 0) {
            continue;
        }

        // Track preprocessor conditionals at global scope.
        if (tok.kind == TokenKind::PpCondStart) {
            ++pp_cond_depth;
            seen_pp_cond_at_global = true;
            if (!seen_non_directive_decl) {
                deps.has_conditional_import = true;
            }
            continue;
        }
        if (tok.kind == TokenKind::PpCondBranch) {
            seen_pp_cond_at_global = true;
            if (!seen_non_directive_decl) {
                deps.has_conditional_import = true;
            }
            continue;
        }
        if (tok.kind == TokenKind::PpCondEnd) {
            if (pp_cond_depth > 0) {
                --pp_cond_depth;
            }
            continue;
        }

        if (tok.kind != TokenKind::Ident) {
            if (tok.kind != TokenKind::Semicolon) {
                seen_non_directive_decl = true;
            }
            continue;
        }

        if (tok.text == "export" && i + 1 < tokens.size() &&
            tokens[i + 1].kind == TokenKind::Ident) {
            if (tokens[i + 1].text == "module") {
                std::size_t next = i + 2;
                if (auto decl = parse_module_decl_name(tokens, next)) {
                    deps.exported_module = std::move(decl->full_name);
                    deps.primary_module = std::move(decl->primary_module);
                    deps.is_partition = decl->is_partition;
                    if (seen_pp_cond_at_global || pp_cond_depth > 0) {
                        deps.has_conditional_import = true;
                    }
                    i = next;
                    continue;
                }
            } else if (tokens[i + 1].text == "import") {
                std::size_t next = i + 2;
                if (auto name = parse_import_name(tokens, next, deps.primary_module)) {
                    add_unique_import(deps.imports, std::move(*name));
                    if (seen_pp_cond_at_global || pp_cond_depth > 0) {
                        deps.has_conditional_import = true;
                    }
                    i = next;
                    continue;
                }
                if (skip_header_unit_import(tokens, next)) {
                    if (seen_pp_cond_at_global || pp_cond_depth > 0) {
                        deps.has_conditional_import = true;
                    }
                    i = next;
                    continue;
                }
            }
        } else if (tok.text == "module") {
            // Global module fragment (`module;`): does not set `impl_module`.
            if (i + 1 < tokens.size() && tokens[i + 1].kind == TokenKind::Semicolon) {
                i = i + 1;
                continue;
            }
            // Private module fragment (`module :private;`): ends preamble and
            // does not set `impl_module` or `is_partition`.
            if (i + 3 < tokens.size() && tokens[i + 1].kind == TokenKind::Colon &&
                tokens[i + 2].kind == TokenKind::Ident && tokens[i + 2].text == "private" &&
                tokens[i + 3].kind == TokenKind::Semicolon) {
                seen_non_directive_decl = true;
                i = i + 3;
                continue;
            }
            std::size_t next = i + 1;
            if (auto decl = parse_module_decl_name(tokens, next)) {
                deps.impl_module = std::move(decl->full_name);
                deps.primary_module = std::move(decl->primary_module);
                deps.is_partition = decl->is_partition;
                if (seen_pp_cond_at_global || pp_cond_depth > 0) {
                    deps.has_conditional_import = true;
                }
                i = next;
                continue;
            }
        } else if (tok.text == "import") {
            std::size_t next = i + 1;
            if (auto name = parse_import_name(tokens, next, deps.primary_module)) {
                add_unique_import(deps.imports, std::move(*name));
                if (seen_pp_cond_at_global || pp_cond_depth > 0) {
                    deps.has_conditional_import = true;
                }
                i = next;
                continue;
            }
            if (skip_header_unit_import(tokens, next)) {
                if (seen_pp_cond_at_global || pp_cond_depth > 0) {
                    deps.has_conditional_import = true;
                }
                i = next;
                continue;
            }
        }

        // Any other global-scope token marks the end of the module/import preamble.
        seen_non_directive_decl = true;
    }

    return deps;
}

} // namespace argo::scanner
