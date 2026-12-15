#include "cpp_format_lex.h"

#include <ctype.h>

typedef struct Lexer {
    StrView source;
    size_t cursor, line_start;
    int line, pending_newlines, pp_token_index, depth;
    bool at_line_start, in_pp, want_header;
    CppFmtLexResult result;
} Lexer;

static bool fail(Lexer *lexer, const char *message) {
    lexer->result.error = message;
    lexer->result.error_line = lexer->line;
    return false;
}

static bool ident_start(char c) {
    // Bytes >= 0x80 are let through so a UTF-8 identifier (or, far more
    // likely, a UTF-8 comment that got here some other way) survives as one
    // token rather than being chopped into punctuation.
    return isalpha((unsigned char)(c)) != 0 || c == '_' || c == '$' ||
           (unsigned char)(c) >= 0x80;
}

bool cpp_fmt_ident_cont(char c) {
    return ident_start(c) || (c >= '0' && c <= '9');
}

bool cpp_fmt_digit(char c) { return c >= '0' && c <= '9'; }

static bool keyword(StrView s) {
    switch (s.len) {
        case 2: return sv_eq_cstr(s, "do") || sv_eq_cstr(s, "if") || sv_eq_cstr(s, "or");
        case 3: return sv_eq_cstr(s, "and") || sv_eq_cstr(s, "asm") || sv_eq_cstr(s, "for") || sv_eq_cstr(s, "int") || sv_eq_cstr(s, "new") ||
                       sv_eq_cstr(s, "not") || sv_eq_cstr(s, "try") || sv_eq_cstr(s, "xor");
        case 4: return sv_eq_cstr(s, "auto") || sv_eq_cstr(s, "bool") || sv_eq_cstr(s, "case") || sv_eq_cstr(s, "char") || sv_eq_cstr(s, "else") ||
                       sv_eq_cstr(s, "enum") || sv_eq_cstr(s, "goto") || sv_eq_cstr(s, "long") || sv_eq_cstr(s, "this") || sv_eq_cstr(s, "true") ||
                       sv_eq_cstr(s, "void") || sv_eq_cstr(s, "compl");
        case 5: return sv_eq_cstr(s, "break") || sv_eq_cstr(s, "catch") || sv_eq_cstr(s, "class") || sv_eq_cstr(s, "const") ||
                       sv_eq_cstr(s, "false") || sv_eq_cstr(s, "float") || sv_eq_cstr(s, "short") || sv_eq_cstr(s, "throw") ||
                       sv_eq_cstr(s, "union") || sv_eq_cstr(s, "using") || sv_eq_cstr(s, "while") || sv_eq_cstr(s, "or_eq");
        case 6: return sv_eq_cstr(s, "and_eq") || sv_eq_cstr(s, "bitor") || sv_eq_cstr(s, "delete") || sv_eq_cstr(s, "double") ||
                       sv_eq_cstr(s, "export") || sv_eq_cstr(s, "extern") || sv_eq_cstr(s, "friend") || sv_eq_cstr(s, "inline") ||
                       sv_eq_cstr(s, "public") || sv_eq_cstr(s, "return") || sv_eq_cstr(s, "signed") || sv_eq_cstr(s, "sizeof") ||
                       sv_eq_cstr(s, "static") || sv_eq_cstr(s, "struct") || sv_eq_cstr(s, "switch") || sv_eq_cstr(s, "typeid") ||
                       sv_eq_cstr(s, "xor_eq") || sv_eq_cstr(s, "not_eq") || sv_eq_cstr(s, "concept");
        case 7: return sv_eq_cstr(s, "alignas") || sv_eq_cstr(s, "alignof") || sv_eq_cstr(s, "bitand") || sv_eq_cstr(s, "default") ||
                       sv_eq_cstr(s, "mutable") || sv_eq_cstr(s, "nullptr") || sv_eq_cstr(s, "private") || sv_eq_cstr(s, "typedef") ||
                       sv_eq_cstr(s, "virtual") || sv_eq_cstr(s, "wchar_t") || sv_eq_cstr(s, "requires");
        case 8: return sv_eq_cstr(s, "char8_t") || sv_eq_cstr(s, "co_await") || sv_eq_cstr(s, "co_yield") || sv_eq_cstr(s, "continue") ||
                       sv_eq_cstr(s, "decltype") || sv_eq_cstr(s, "explicit") || sv_eq_cstr(s, "noexcept") || sv_eq_cstr(s, "operator") ||
                       sv_eq_cstr(s, "register") || sv_eq_cstr(s, "template") || sv_eq_cstr(s, "typename") || sv_eq_cstr(s, "unsigned") ||
                       sv_eq_cstr(s, "volatile");
        case 9: return sv_eq_cstr(s, "char16_t") || sv_eq_cstr(s, "char32_t") || sv_eq_cstr(s, "co_return") ||
                       sv_eq_cstr(s, "consteval") || sv_eq_cstr(s, "constexpr") || sv_eq_cstr(s, "constinit") ||
                       sv_eq_cstr(s, "namespace") || sv_eq_cstr(s, "protected");
        case 10: return sv_eq_cstr(s, "const_cast");
        case 12: return sv_eq_cstr(s, "dynamic_cast") || sv_eq_cstr(s, "static_cast") || sv_eq_cstr(s, "thread_local");
        case 13: return sv_eq_cstr(s, "static_assert");
        case 16: return sv_eq_cstr(s, "reinterpret_cast");
        default: return false;
    }
}

// Keywords that name (part of) a type, and so make a following `*`/`&` a
// declarator rather than a binary operator: `char *p`, `auto &x`.
bool cpp_fmt_type_keyword(StrView s) {
    return sv_eq_cstr(s, "void") || sv_eq_cstr(s, "bool") || sv_eq_cstr(s, "char") || sv_eq_cstr(s, "char8_t") || sv_eq_cstr(s, "char16_t") ||
           sv_eq_cstr(s, "char32_t") || sv_eq_cstr(s, "wchar_t") || sv_eq_cstr(s, "short") || sv_eq_cstr(s, "int") || sv_eq_cstr(s, "long") ||
           sv_eq_cstr(s, "signed") || sv_eq_cstr(s, "unsigned") || sv_eq_cstr(s, "float") || sv_eq_cstr(s, "double") || sv_eq_cstr(s, "auto") ||
           sv_eq_cstr(s, "const") || sv_eq_cstr(s, "volatile") || sv_eq_cstr(s, "constexpr") || sv_eq_cstr(s, "static") ||
           sv_eq_cstr(s, "extern") || sv_eq_cstr(s, "inline") || sv_eq_cstr(s, "mutable") || sv_eq_cstr(s, "register") ||
           sv_eq_cstr(s, "typename") || sv_eq_cstr(s, "struct") || sv_eq_cstr(s, "class") || sv_eq_cstr(s, "union") || sv_eq_cstr(s, "enum") ||
           sv_eq_cstr(s, "thread_local") || sv_eq_cstr(s, "constinit") || sv_eq_cstr(s, "consteval");
}

// Keyword-shaped things that take a `(` with no space before it, the way a
// call does. `if (x)` gets a space; `sizeof(x)` does not.
bool cpp_fmt_function_like_keyword(StrView s) {
    return sv_eq_cstr(s, "sizeof") || sv_eq_cstr(s, "alignof") || sv_eq_cstr(s, "alignas") || sv_eq_cstr(s, "decltype") ||
           sv_eq_cstr(s, "typeid") || sv_eq_cstr(s, "noexcept") || sv_eq_cstr(s, "static_assert") || sv_eq_cstr(s, "static_cast") ||
           sv_eq_cstr(s, "const_cast") || sv_eq_cstr(s, "dynamic_cast") || sv_eq_cstr(s, "reinterpret_cast") ||
           sv_eq_cstr(s, "requires") || sv_eq_cstr(s, "__attribute__") || sv_eq_cstr(s, "__declspec") || sv_eq_cstr(s, "operator");
}

bool cpp_fmt_control_keyword(StrView s) {
    return sv_eq_cstr(s, "if") || sv_eq_cstr(s, "while") || sv_eq_cstr(s, "for") || sv_eq_cstr(s, "switch") || sv_eq_cstr(s, "catch");
}

// Punctuators, longest first so the scan is a plain prefix match. Digraphs
// (`<%`, `:>`, `%:`) are deliberately absent: `std::vector<::T>` needs `<` and
// `::` to lex separately, which is also what every compiler since C++11 does.
static const char *const punctuators[] = {
    "<=>", "...", "<<=", ">>=", "->*",
    "::", "->", "++", "--", "<<", ">>", "<=", ">=", "==", "!=", "&&", "||",
    "+=", "-=", "*=", "/=", "%=", "^=", "&=", "|=", ".*", "##",
    "{", "}", "[", "]", "(", ")", "<", ">", ";", ":", "?", ".", "+", "-",
    "*", "/", "%", "^", "&", "|", "~", "!", "=", ",", "#", "@", "\\",
};

static void scan_ud_suffix(Lexer *lexer) {
    const StrView source = lexer->source;
    if (lexer->cursor >= source.len || !ident_start(source.ptr[lexer->cursor])) return;
    while (lexer->cursor < source.len && cpp_fmt_ident_cont(source.ptr[lexer->cursor])) lexer->cursor++;
}

static void push(Lexer *lexer, CppFmtTokenKind k, size_t start, int start_line) {
    CppFmtLexToken token = {
        .kind = k,
        .text = sv_sub(lexer->source, start, lexer->cursor - start),
        .off = start,
        .col = (int)(start - lexer->line_start),
        .line = start_line,
        .end_line = lexer->line,
        .newlines_before = lexer->pending_newlines,
        .starts_line = lexer->at_line_start,
        .pp = lexer->in_pp,
        .pp_lead = lexer->in_pp && lexer->pp_token_index == 0,
    };
    array_push(&lexer->result.tokens, token);
    lexer->pending_newlines = 0;
    lexer->at_line_start = false;
    if (lexer->in_pp) lexer->pp_token_index++;
}

static void scan_line_comment(Lexer *lexer) {
    while (lexer->cursor < lexer->source.len && lexer->source.ptr[lexer->cursor] != '\n') {
        // A `//` comment continued with a backslash swallows the next line
        // too. Rare, but getting it wrong would turn the next line of code
        // into something this formatter moves around freely.
        if (lexer->source.ptr[lexer->cursor] == '\\' && lexer->cursor + 1 < lexer->source.len &&
            (lexer->source.ptr[lexer->cursor + 1] == '\n' || (lexer->source.ptr[lexer->cursor + 1] == '\r' && lexer->cursor + 2 < lexer->source.len && lexer->source.ptr[lexer->cursor + 2] == '\n'))) {
            lexer->cursor += (lexer->source.ptr[lexer->cursor + 1] == '\n') ? 2 : 3;
            lexer->line++;
            continue;
        }
        lexer->cursor++;
    }
}

static bool scan_block_comment(Lexer *lexer) {
    lexer->cursor += 2;
    while (lexer->cursor + 1 < lexer->source.len) {
        if (lexer->source.ptr[lexer->cursor] == '*' && lexer->source.ptr[lexer->cursor + 1] == '/') {
            lexer->cursor += 2;
            return true;
        }
        if (lexer->source.ptr[lexer->cursor] == '\n') lexer->line++;
        lexer->cursor++;
    }
    return fail(lexer, "unterminated /* comment");
}

static bool scan_string(Lexer *lexer, bool raw) {
    if (raw) {
        // R"delim( ... )delim" -- the delimiter is up to 16 characters and
        // the body is completely uninterpreted, backslashes included.
        lexer->cursor++;  // past the opening quote
        size_t dstart = lexer->cursor;
        while (lexer->cursor < lexer->source.len && lexer->source.ptr[lexer->cursor] != '(' && lexer->cursor - dstart <= 16) lexer->cursor++;
        if (lexer->cursor >= lexer->source.len || lexer->source.ptr[lexer->cursor] != '(') return fail(lexer, "malformed raw string literal");
        const StrView delimiter = sv_sub(lexer->source, dstart, lexer->cursor - dstart);
        lexer->cursor++;
        while (lexer->cursor < lexer->source.len) {
            if (lexer->source.ptr[lexer->cursor] == '\n') {
                lexer->line++;
                lexer->cursor++;
                continue;
            }
            const size_t remaining = lexer->source.len - lexer->cursor;
            if (lexer->source.ptr[lexer->cursor] == ')' && remaining >= delimiter.len + 2 &&
                sv_eq(sv_sub(lexer->source, lexer->cursor + 1, delimiter.len), delimiter) && lexer->source.ptr[lexer->cursor + 1 + delimiter.len] == '"') {
                lexer->cursor += delimiter.len + 2;
                return true;
            }
            lexer->cursor++;
        }
        return fail(lexer, "unterminated raw string literal");
    }
    lexer->cursor++;
    while (lexer->cursor < lexer->source.len) {
        char c = lexer->source.ptr[lexer->cursor];
        if (c == '\\' && lexer->cursor + 1 < lexer->source.len) {
            if (lexer->source.ptr[lexer->cursor + 1] == '\n') lexer->line++;
            lexer->cursor += 2;
            continue;
        }
        if (c == '"') {
            lexer->cursor++;
            return true;
        }
        if (c == '\n') return fail(lexer, "unterminated string literal");
        lexer->cursor++;
    }
    return fail(lexer, "unterminated string literal");
}

static bool scan_char(Lexer *lexer) {
    lexer->cursor++;
    while (lexer->cursor < lexer->source.len) {
        char c = lexer->source.ptr[lexer->cursor];
        if (c == '\\' && lexer->cursor + 1 < lexer->source.len) {
            if (lexer->source.ptr[lexer->cursor + 1] == '\n') lexer->line++;
            lexer->cursor += 2;
            continue;
        }
        if (c == '\'') {
            lexer->cursor++;
            return true;
        }
        if (c == '\n') return fail(lexer, "unterminated character literal");
        lexer->cursor++;
    }
    return fail(lexer, "unterminated character literal");
}

static void scan_number(Lexer *lexer) {
    // A preprocessing-number, which is deliberately looser than any real
    // numeric literal: it is whatever the compiler's own lexer would hand the
    // parser, so `0x1p-3`, `1'000'000`, `3.5f` and the user-defined `42_km`
    // all come out as one token without this having to know what they mean.
    if (lexer->source.ptr[lexer->cursor] == '.') lexer->cursor++;
    while (lexer->cursor < lexer->source.len) {
        char c = lexer->source.ptr[lexer->cursor];
        if ((c == 'e' || c == 'E' || c == 'p' || c == 'P') && lexer->cursor + 1 < lexer->source.len &&
            (lexer->source.ptr[lexer->cursor + 1] == '+' || lexer->source.ptr[lexer->cursor + 1] == '-')) {
            lexer->cursor += 2;
            continue;
        }
        if (c == '\'' && lexer->cursor + 1 < lexer->source.len && cpp_fmt_ident_cont(lexer->source.ptr[lexer->cursor + 1]) && lexer->cursor > 0 &&
            cpp_fmt_ident_cont(lexer->source.ptr[lexer->cursor - 1])) {
            // A C++14 digit separator, which only ever sits between two
            // digits. Anywhere else a quote starts a character literal.
            lexer->cursor += 2;
            continue;
        }
        if (cpp_fmt_ident_cont(c) || c == '.') {
            lexer->cursor++;
            continue;
        }
        break;
    }
}

static bool run(Lexer *lexer) {
    const size_t n = lexer->source.len;
    while (lexer->cursor < n) {
        // Whitespace, newlines and line splices between tokens.
        while (lexer->cursor < n) {
            char c = lexer->source.ptr[lexer->cursor];
            if (c == '\n') {
                lexer->line++;
                lexer->pending_newlines++;
                lexer->at_line_start = true;
                lexer->cursor++;
                lexer->line_start = lexer->cursor;
                if (lexer->in_pp) {
                    lexer->in_pp = false;
                    lexer->want_header = false;
                }
                continue;
            }
            if (c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v') {
                lexer->cursor++;
                continue;
            }
            if (c == '\\' && lexer->cursor + 1 < n &&
                (lexer->source.ptr[lexer->cursor + 1] == '\n' || (lexer->source.ptr[lexer->cursor + 1] == '\r' && lexer->cursor + 2 < n && lexer->source.ptr[lexer->cursor + 2] == '\n'))) {
                // Inside a directive this is the ordinary multi-line `#define`
                // and the directive continues. Outside one -- GCC's own
                // <mmintrin.h> does it, so refusing outright is too strict --
                // it splices the two lines together before anything else
                // happens. That only matters when the splice is *tight* on
                // both sides, because then it welds two spellings into one
                // token that this formatter would be free to pull apart
                // again; with whitespace on either side it is whitespace.
                // Keep those safe splices as explicit layout requests.
                bool tight = lexer->cursor > 0 && !isspace((unsigned char)(lexer->source.ptr[lexer->cursor - 1]));
                size_t after = lexer->cursor + ((lexer->source.ptr[lexer->cursor + 1] == '\n') ? 2 : 3);
                tight = tight && after < n &&
                        !isspace((unsigned char)(lexer->source.ptr[after]));
                if (!lexer->in_pp && tight) {
                    return fail(lexer, "backslash line continuation joins two tokens");
                }
                if (!lexer->in_pp && lexer->pending_newlines == 0 && lexer->result.tokens.len && !array_last(&lexer->result.tokens).pp) {
                    array_last(&lexer->result.tokens).continuation_after = true;
                }
                lexer->cursor = after;
                lexer->line++;
                lexer->line_start = lexer->cursor;
                continue;
            }
            break;
        }
        if (lexer->cursor >= n) break;

        const size_t start = lexer->cursor;
        const int start_line = lexer->line;
        const char c = lexer->source.ptr[lexer->cursor];

        if (c == '/' && lexer->cursor + 1 < n && lexer->source.ptr[lexer->cursor + 1] == '/') {
            scan_line_comment(lexer);
            push(lexer, CPP_FMT_LINE_COMMENT, start, start_line);
            continue;
        }
        if (c == '/' && lexer->cursor + 1 < n && lexer->source.ptr[lexer->cursor + 1] == '*') {
            if (!scan_block_comment(lexer)) return false;
            push(lexer, CPP_FMT_BLOCK_COMMENT, start, start_line);
            // A directive is a sequence of tokens up to the first newline;
            // a comment that spans one ends it as far as this is concerned.
            if (lexer->in_pp && lexer->line != start_line) {
                lexer->in_pp = false;
                lexer->want_header = false;
            }
            continue;
        }
        if (c == '#' && lexer->at_line_start && !lexer->in_pp) {
            lexer->in_pp = true;
            lexer->pp_token_index = 0;
        }
        if (lexer->want_header && c == '<') {
            size_t j = lexer->cursor + 1;
            while (j < n && lexer->source.ptr[j] != '>' && lexer->source.ptr[j] != '\n') j++;
            if (j < n && lexer->source.ptr[j] == '>') {
                lexer->cursor = j + 1;
                lexer->want_header = false;
                push(lexer, CPP_FMT_HEADER_NAME, start, start_line);
                continue;
            }
        }
        if (ident_start(c)) {
            while (lexer->cursor < n && cpp_fmt_ident_cont(lexer->source.ptr[lexer->cursor])) lexer->cursor++;
            StrView word = sv_sub(lexer->source, start, lexer->cursor - start);
            bool raw = word.len && word.ptr[word.len - 1] == 'R';
            StrView stem = raw ? sv_sub(word, 0, word.len - 1) : word;
            bool str_prefix = !stem.len || sv_eq_cstr(stem, "L") || sv_eq_cstr(stem, "u") || sv_eq_cstr(stem, "U") ||
                              sv_eq_cstr(stem, "u8");
            if (lexer->cursor < n && lexer->source.ptr[lexer->cursor] == '"' && str_prefix && word.len <= 3) {
                if (!scan_string(lexer, raw)) return false;
                scan_ud_suffix(lexer);
                push(lexer, CPP_FMT_STRING, start, start_line);
                continue;
            }
            if (lexer->cursor < n && lexer->source.ptr[lexer->cursor] == '\'' && !raw && str_prefix && word.len <= 2) {
                if (!scan_char(lexer)) return false;
                scan_ud_suffix(lexer);
                push(lexer, CPP_FMT_CHAR, start, start_line);
                continue;
            }
            CppFmtTokenKind k = keyword(word) ? CPP_FMT_KEYWORD : CPP_FMT_IDENT;
            push(lexer, k, start, start_line);
            if (lexer->in_pp && lexer->pp_token_index == 2 &&
                (sv_eq_cstr(word, "include") || sv_eq_cstr(word, "include_next") || sv_eq_cstr(word, "import"))) {
                lexer->want_header = true;
            }
            continue;
        }
        if (cpp_fmt_digit(c) || (c == '.' && lexer->cursor + 1 < n && cpp_fmt_digit(lexer->source.ptr[lexer->cursor + 1]))) {
            scan_number(lexer);
            push(lexer, CPP_FMT_NUMBER, start, start_line);
            continue;
        }
        if (c == '"') {
            if (!scan_string(lexer, false)) return false;
            scan_ud_suffix(lexer);
            push(lexer, CPP_FMT_STRING, start, start_line);
            continue;
        }
        if (c == '\'') {
            if (!scan_char(lexer)) return false;
            scan_ud_suffix(lexer);
            push(lexer, CPP_FMT_CHAR, start, start_line);
            continue;
        }
        bool matched = false;
        for (size_t j = 0; j < sizeof(punctuators) / sizeof(*punctuators); j++) {
            StrView punct = sv_from_cstr(punctuators[j]);
            if (sv_starts_with(sv_tail(lexer->source, lexer->cursor), punct)) {
                lexer->cursor += punct.len;
                matched = true;
                break;
            }
        }
        if (!matched) {
            // A byte no C++ lexer would produce (a stray control character).
            // Refusing beats silently dropping it.
            return fail(lexer, "unexpected character in source");
        }
        if (lexer->source.ptr[start] == '(' || lexer->source.ptr[start] == '[' || lexer->source.ptr[start] == '{') {
            if (++lexer->depth > CPP_FMT_MAX_NEST) return fail(lexer, "brackets nested too deeply to format");
        } else if (lexer->source.ptr[start] == ')' || lexer->source.ptr[start] == ']' || lexer->source.ptr[start] == '}') {
            if (lexer->depth > 0) lexer->depth--;
        }
        push(lexer, CPP_FMT_PUNCT, start, start_line);
    }
    return true;
}

CppFmtLexResult cpp_fmt_lex(StrView source) {
    Lexer lexer = {.source = source, .line = 1, .at_line_start = true};
    lexer.result.ok = run(&lexer);
    return lexer.result;
}

static Str squeeze_comment(StrView text) {
    Str out = STR_INIT;
    bool space = false;
    for (size_t i = 0; i < text.len; i++) {
        const char c = text.ptr[i];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            space = true;
            continue;
        }
        if (space && out.len) str_push(&out, ' ');
        space = false;
        str_push(&out, c);
    }
    return out;
}

static bool same_comment(StrView before, StrView after) {
    Str a = squeeze_comment(before);
    Str b = squeeze_comment(after);
    const bool equal = sv_eq(str_view(&a), str_view(&b));
    str_free(&a);
    str_free(&b);
    return equal;
}

static void token_reason(Str *out, StrView token, const char *suffix) {
    str_set(out, SV_LIT("token `"));
    str_append(out, token);
    str_push(out, '`');
    str_append_cstr(out, suffix);
}

bool cpp_fmt_verify_tokens(const CppFmtLexTokens *before, const CppFmtLexTokens *after, Str *reason, int *line) {
    size_t i = 0;
    while (i < before->len && i < after->len) {
        const CppFmtLexToken *a = &before->items[i], *b = &after->items[i];
        const bool comment = a->kind == CPP_FMT_LINE_COMMENT || a->kind == CPP_FMT_BLOCK_COMMENT;
        if (a->kind != b->kind || (!comment && !sv_eq(a->text, b->text))) {
            token_reason(reason, a->text, " became `");
            str_append(reason, b->text);
            str_push(reason, '`');
        } else if (comment && !sv_eq(a->text, b->text) && !same_comment(a->text, b->text)) {
            str_set(reason, SV_LIT("a comment changed"));
        } else if (a->pp != b->pp) {
            token_reason(reason, a->text, " moved across a preprocessor directive");
        } else {
            i++;
            continue;
        }
        *line = a->line;
        return false;
    }
    if (i < before->len) {
        token_reason(reason, before->items[i].text, " was dropped");
        *line = before->items[i].line;
        return false;
    }
    if (i < after->len) {
        token_reason(reason, after->items[i].text, " appeared");
        *line = 0;
        return false;
    }
    return true;
}
