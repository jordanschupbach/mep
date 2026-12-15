// mep's own Swift formatter and the lexer it shares with mep-swift-lsp: see
// swift_format.h.
#include "swift_format.h"

#include <ctype.h>
#include <string.h>

#include "base/mem.h"

typedef ARRAY(int) IntArray;

static bool is_ident_start(unsigned char c) { return isalpha(c) || c == '_' || c >= 0x80; }
static bool is_ident_char(unsigned char c) { return isalnum(c) || c == '_' || c >= 0x80; }
static bool is_op_char(char c) { return c != '\0' && strchr("/=-+!*%<>&|^~?", c) != NULL; }

// Whether `s` holds the literal `lit` at `pos` (std::string_view::compare(pos, n, lit) == 0).
static bool at_is(StrView s, size_t pos, const char *lit) {
    const size_t n = strlen(lit);
    return pos <= s.len && s.len - pos >= n && memcmp(s.ptr + pos, lit, n) == 0;
}

static const char *const kKeywords[] = {
    "associatedtype", "class", "deinit", "enum", "extension", "fileprivate", "func", "import", "init",
    "inout", "internal", "let", "operator", "private", "precedencegroup", "protocol", "public", "rethrows",
    "static", "struct", "subscript", "typealias", "var", "break", "case", "catch", "continue", "default",
    "defer", "do", "else", "fallthrough", "for", "guard", "if", "in", "repeat", "return", "throw", "switch",
    "where", "while", "Any", "as", "await", "false", "is", "nil", "self", "Self", "super", "throws", "true",
    "try",
};

bool swift_is_keyword(StrView word) {
    for (size_t i = 0; i < sizeof kKeywords / sizeof kKeywords[0]; i++) {
        if (sv_eq_cstr(word, kKeywords[i])) return true;
    }
    return false;
}

// Whether the character before `i` leaves an operator starting at `i` left-bound (Swift's rule:
// anything but whitespace, an opening bracket, `,` `;` `:` or the start of the file).
static bool left_bound_at(StrView s, size_t i) {
    if (i == 0) return false;
    const char c = s.ptr[i - 1];
    return !(c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '(' || c == '[' || c == '{' || c == ',' ||
             c == ';' || c == ':');
}

// Whether the character at `i` (just after an operator) leaves it right-bound.
static bool right_bound_at(StrView s, size_t i) {
    if (i >= s.len) return false;
    const char c = s.ptr[i];
    return !(c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == ')' || c == ']' || c == '}' || c == ',' ||
             c == ';' || c == ':');
}

// --- The lexer -------------------------------------------------------------------------------

typedef struct Lexer {
    StrView s;
    size_t i;
    int line;
    size_t line_start;
    SwiftTokenList out;
    Str error;
    int error_line;
    bool has_error;
    bool line_has_code;  // a token other than whitespace on the current line so far
} Lexer;

static void lex_fail(Lexer *lx, const char *what, int line) {
    if (!lx->has_error) {
        lx->has_error = true;
        str_set(&lx->error, sv_from_cstr(what));
        lx->error_line = line;
    }
}

static void lex_advance_to(Lexer *lx, size_t end) {
    for (; lx->i < end; lx->i++) {
        if (lx->s.ptr[lx->i] == '\n') {
            lx->line++;
            lx->line_start = lx->i + 1;
        }
    }
}

static void lex_emit(Lexer *lx, SwiftTokKind kind, size_t start, size_t end) {
    SwiftToken t;
    t.kind = kind;
    t.text = sv_sub(lx->s, start, end - start);
    t.offset = start;
    t.line = lx->line;
    t.col = (int)(start - lx->line_start);
    lex_advance_to(lx, end);
    t.end_line = lx->line;
    if (end > start && lx->s.ptr[end - 1] == '\n') t.end_line = lx->line - 1;
    array_push(&lx->out, t);
    lx->line_has_code = kind != SWIFT_TOK_NEWLINE;
}

// The last significant token (not a comment or newline), or NULL.
static const SwiftToken *lex_prev_sig(const Lexer *lx) {
    for (size_t k = lx->out.len; k-- > 0;) {
        const SwiftTokKind kk = lx->out.items[k].kind;
        if (kk == SWIFT_TOK_COMMENT || kk == SWIFT_TOK_DOC_COMMENT || kk == SWIFT_TOK_NEWLINE) continue;
        return &lx->out.items[k];
    }
    return NULL;
}

// The end of a block comment starting at `p` ("/*"), nested ones included.
static size_t block_comment_end(Lexer *lx, size_t p) {
    const int start_line = lx->line;
    int depth = 0;
    size_t j = p;
    while (j < lx->s.len) {
        if (at_is(lx->s, j, "/*")) {
            depth++;
            j += 2;
        } else if (at_is(lx->s, j, "*/")) {
            depth--;
            j += 2;
            if (depth == 0) return j;
        } else {
            j++;
        }
    }
    lex_fail(lx, "unterminated block comment", start_line);
    return lx->s.len;
}

static size_t string_end(Lexer *lx, size_t p, int start_line);

// Skips an interpolation's code from just after its `(` to just after the matching `)`.
static size_t skip_interpolation(Lexer *lx, size_t j, bool multiline, int start_line) {
    const StrView s = lx->s;
    int depth = 1;
    while (j < s.len) {
        const char c = s.ptr[j];
        if (c == '"' || (c == '#' && j + 1 < s.len && (s.ptr[j + 1] == '#' || s.ptr[j + 1] == '"'))) {
            const size_t e = string_end(lx, j, start_line);
            if (e == 0) return s.len;
            j = e;
            continue;
        }
        if (c == '\n' && !multiline) {
            lex_fail(lx, "unterminated string literal", start_line);
            return j;
        }
        if (at_is(s, j, "//")) {
            while (j < s.len && s.ptr[j] != '\n') j++;
            continue;
        }
        if (at_is(s, j, "/*")) {
            j = block_comment_end(lx, j);
            continue;
        }
        if (c == '(') depth++;
        if (c == ')' && --depth == 0) return j + 1;
        j++;
    }
    lex_fail(lx, "unterminated string interpolation", start_line);
    return s.len;
}

static bool string_closes_at(StrView s, size_t q, bool multiline, size_t hashes) {
    if (multiline) {
        if (!at_is(s, q, "\"\"\"")) return false;
        q += 3;
    } else {
        if (s.ptr[q] != '"') return false;
        q++;
    }
    for (size_t h = 0; h < hashes; h++, q++) {
        if (q >= s.len || s.ptr[q] != '#') return false;
    }
    return true;
}

// The end of a string literal at `p` (its `#`s or its opening quote); 0 when `p` is not one.
static size_t string_end(Lexer *lx, size_t p, int start_line) {
    const StrView s = lx->s;
    size_t j = p;
    size_t hashes = 0;
    while (j < s.len && s.ptr[j] == '#') {
        hashes++;
        j++;
    }
    if (j >= s.len || s.ptr[j] != '"') return 0;
    const bool multiline = at_is(s, j, "\"\"\"");
    j += multiline ? 3 : 1;
    while (j < s.len) {
        const char c = s.ptr[j];
        if (string_closes_at(s, j, multiline, hashes)) return j + (multiline ? 3 : 1) + hashes;
        if (c == '\n' && !multiline) {
            lex_fail(lx, "unterminated string literal", start_line);
            return j;
        }
        if (c == '\\') {
            size_t q = j + 1;
            size_t h = 0;
            while (h < hashes && q < s.len && s.ptr[q] == '#') {
                h++;
                q++;
            }
            if (h == hashes) {
                if (q < s.len && s.ptr[q] == '(') {
                    j = skip_interpolation(lx, q + 1, multiline, start_line);
                    continue;
                }
                j = q + 1;  // an escaped character (also \" and \\)
                continue;
            }
        }
        j++;
    }
    lex_fail(lx, multiline ? "unterminated multi-line string literal" : "unterminated string literal", start_line);
    return s.len;
}

// A bare /regex/ where an expression starts: the next character is not a space and a closing
// `/` follows on the same line.
static size_t bare_regex_end(const Lexer *lx, size_t p) {
    const StrView s = lx->s;
    if (p + 1 >= s.len) return 0;
    const char n = s.ptr[p + 1];
    if (n == ' ' || n == '\t' || n == '\n' || n == '/' || n == '*' || n == '=') return 0;
    if (left_bound_at(s, p)) return 0;
    const SwiftToken *prev = lex_prev_sig(lx);
    if (prev) {
        const SwiftTokKind k = prev->kind;
        if (k == SWIFT_TOK_IDENTIFIER || k == SWIFT_TOK_NUMBER || k == SWIFT_TOK_STRING || k == SWIFT_TOK_REGEX) return 0;
        if (k == SWIFT_TOK_KEYWORD && !sv_eq_cstr(prev->text, "return") && !sv_eq_cstr(prev->text, "in") &&
            !sv_eq_cstr(prev->text, "case") && !sv_eq_cstr(prev->text, "try") && !sv_eq_cstr(prev->text, "await") &&
            !sv_eq_cstr(prev->text, "if") && !sv_eq_cstr(prev->text, "where")) {
            return 0;
        }
        if (k == SWIFT_TOK_PUNCT &&
            (sv_eq_cstr(prev->text, ")") || sv_eq_cstr(prev->text, "]") || sv_eq_cstr(prev->text, "}"))) {
            return 0;
        }
    }
    size_t j = p + 1;
    int depth = 0;  // a `/` inside a character class does not close
    while (j < s.len && s.ptr[j] != '\n') {
        const char c = s.ptr[j];
        if (c == '\\') {
            j += 2;
            continue;
        }
        if (c == '[') depth++;
        if (c == ']' && depth > 0) depth--;
        if (c == '/' && depth == 0) {
            // `a / b / c` is division: a regex's closing `/` is not followed by an operand.
            if (j + 1 < s.len && is_ident_char((unsigned char)s.ptr[j + 1])) return 0;
            return j + 1;
        }
        j++;
    }
    return 0;
}

// #/.../# (any number of #s; multi-line when the opening #/ ends its line).
static size_t extended_regex_end(const Lexer *lx, size_t p) {
    const StrView s = lx->s;
    size_t j = p;
    size_t hashes = 0;
    while (j < s.len && s.ptr[j] == '#') {
        hashes++;
        j++;
    }
    if (j >= s.len || s.ptr[j] != '/') return 0;
    j++;
    Str close = STR_INIT;
    str_push(&close, '/');
    for (size_t h = 0; h < hashes; h++) str_push(&close, '#');
    const size_t e = sv_find(s, str_view(&close), j);
    const size_t close_len = close.len;
    str_free(&close);
    if (e == SV_NPOS) return 0;
    const size_t nl = sv_find_char(s, '\n', j);
    if (nl != SV_NPOS && nl < e) {
        // Multi-line only when the opening delimiter ends its line.
        size_t q = j;
        while (q < nl && (s.ptr[q] == ' ' || s.ptr[q] == '\t')) q++;
        if (q != nl) return 0;
    }
    return e + close_len;
}

static bool is_directive_word(StrView w) {
    return sv_eq_cstr(w, "if") || sv_eq_cstr(w, "elseif") || sv_eq_cstr(w, "else") || sv_eq_cstr(w, "endif") ||
           sv_eq_cstr(w, "sourceLocation") || sv_eq_cstr(w, "error") || sv_eq_cstr(w, "warning");
}

static void lex_next(Lexer *lx) {
    const StrView s = lx->s;
    const size_t p = lx->i;
    const char c = s.ptr[p];
    if (c == '\n') {
        lex_emit(lx, SWIFT_TOK_NEWLINE, p, p + 1);
        return;
    }
    if (c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v') {
        lex_advance_to(lx, p + 1);
        return;
    }
    if (at_is(s, p, "//")) {
        size_t e = sv_find_char(s, '\n', p);
        if (e == SV_NPOS) e = s.len;
        size_t te = e;
        while (te > p + 2 && (s.ptr[te - 1] == '\r' || s.ptr[te - 1] == ' ' || s.ptr[te - 1] == '\t')) te--;
        const bool doc = at_is(s, p, "///") && !at_is(s, p, "////");
        lex_emit(lx, doc ? SWIFT_TOK_DOC_COMMENT : SWIFT_TOK_COMMENT, p, te);
        return;
    }
    if (at_is(s, p, "/*")) {
        const size_t e = block_comment_end(lx, p);
        const bool doc = at_is(s, p, "/**") && !at_is(s, p, "/**/") && !at_is(s, p, "/***");
        lex_emit(lx, doc ? SWIFT_TOK_DOC_COMMENT : SWIFT_TOK_COMMENT, p, e);
        return;
    }
    if (c == '"' || (c == '#' && p + 1 < s.len && (s.ptr[p + 1] == '"' || s.ptr[p + 1] == '#'))) {
        const int sl = lx->line;
        const size_t e = string_end(lx, p, sl);
        if (e > 0) {
            lex_emit(lx, SWIFT_TOK_STRING, p, e);
            return;
        }
        const size_t r = extended_regex_end(lx, p);
        if (r > 0) {
            lex_emit(lx, SWIFT_TOK_REGEX, p, r);
            return;
        }
    }
    if (c == '#') {
        if (p + 1 < s.len && s.ptr[p + 1] == '/') {
            const size_t r = extended_regex_end(lx, p);
            if (r > 0) {
                lex_emit(lx, SWIFT_TOK_REGEX, p, r);
                return;
            }
        }
        size_t j = p + 1;
        while (j < s.len && is_ident_char((unsigned char)s.ptr[j])) j++;
        const StrView word = sv_sub(s, p + 1, j - p - 1);
        if (!lx->line_has_code && is_directive_word(word)) {
            // The whole line, up to a trailing // comment.
            size_t e = j;
            while (e < s.len && s.ptr[e] != '\n') {
                if (s.ptr[e] == '"') {
                    const size_t se = string_end(lx, e, lx->line);
                    e = se > e ? se : e + 1;
                    continue;
                }
                if (at_is(s, e, "//") || at_is(s, e, "/*")) break;
                e++;
            }
            while (e > j && (s.ptr[e - 1] == ' ' || s.ptr[e - 1] == '\t' || s.ptr[e - 1] == '\r')) e--;
            lex_emit(lx, SWIFT_TOK_DIRECTIVE, p, e);
            return;
        }
        lex_emit(lx, word.len == 0 ? SWIFT_TOK_PUNCT : SWIFT_TOK_POUND, p, j);
        return;
    }
    if (c == '@') {
        size_t j = p + 1;
        while (j < s.len && is_ident_char((unsigned char)s.ptr[j])) j++;
        lex_emit(lx, j > p + 1 ? SWIFT_TOK_ATTRIBUTE : SWIFT_TOK_PUNCT, p, j);
        return;
    }
    if (c == '`') {
        const size_t e = sv_find_char(s, '`', p + 1);
        if (e != SV_NPOS && sv_find_char(sv_sub(s, p, e - p), '\n', 0) == SV_NPOS) {
            lex_emit(lx, SWIFT_TOK_IDENTIFIER, p, e + 1);
            return;
        }
        lex_emit(lx, SWIFT_TOK_PUNCT, p, p + 1);
        return;
    }
    if (c == '$') {
        size_t j = p + 1;
        while (j < s.len && is_ident_char((unsigned char)s.ptr[j])) j++;
        lex_emit(lx, SWIFT_TOK_IDENTIFIER, p, j);
        return;
    }
    if (is_ident_start((unsigned char)c)) {
        size_t j = p + 1;
        while (j < s.len && is_ident_char((unsigned char)s.ptr[j])) j++;
        const StrView word = sv_sub(s, p, j - p);
        // A keyword after `.` is a member name (x.default, .init is still init).
        const SwiftToken *prev = lex_prev_sig(lx);
        const bool after_dot = prev && prev->kind == SWIFT_TOK_PUNCT && sv_eq_cstr(prev->text, ".") &&
                               !sv_eq_cstr(word, "init") && !sv_eq_cstr(word, "self") && !sv_eq_cstr(word, "Type");
        lex_emit(lx, !after_dot && swift_is_keyword(word) ? SWIFT_TOK_KEYWORD : SWIFT_TOK_IDENTIFIER, p, j);
        return;
    }
    if (isdigit((unsigned char)c)) {
        size_t j = p + 1;
        const bool hex = c == '0' && j < s.len && (s.ptr[j] == 'x' || s.ptr[j] == 'X');
        if (c == '0' && j < s.len && s.ptr[j] != '\0' && strchr("xXbBoO", s.ptr[j])) j++;
        while (j < s.len) {
            const char d = s.ptr[j];
            if (isalnum((unsigned char)d) || d == '_') {
                const bool exp = hex ? (d == 'p' || d == 'P') : (d == 'e' || d == 'E');
                j++;
                if (exp && j < s.len && (s.ptr[j] == '+' || s.ptr[j] == '-')) j++;
                continue;
            }
            if (d == '.' && j + 1 < s.len &&
                (isdigit((unsigned char)s.ptr[j + 1]) || (hex && isxdigit((unsigned char)s.ptr[j + 1])))) {
                j++;
                continue;
            }
            break;
        }
        lex_emit(lx, SWIFT_TOK_NUMBER, p, j);
        return;
    }
    if (c == '/') {
        const size_t r = bare_regex_end(lx, p);
        if (r > 0) {
            lex_emit(lx, SWIFT_TOK_REGEX, p, r);
            return;
        }
    }
    if (c == '.') {
        // `.` alone is punctuation; an operator may start with dots (..., ..<, .*).
        size_t j = p + 1;
        if (j < s.len && (s.ptr[j] == '.' || is_op_char(s.ptr[j]))) {
            while (j < s.len && (s.ptr[j] == '.' || is_op_char(s.ptr[j]))) j++;
            lex_emit(lx, SWIFT_TOK_OPERATOR, p, j);
            return;
        }
        lex_emit(lx, SWIFT_TOK_PUNCT, p, p + 1);
        return;
    }
    if (is_op_char(c)) {
        // A postfix `?` or `!` (optional chaining, force unwrap) stands alone.
        if ((c == '?' || c == '!') && left_bound_at(s, p)) {
            const size_t j = p + 1;
            if (!(c == '!' && j < s.len && s.ptr[j] == '=')) {  // a!=b, a!==b: Swift reads the whole run
                lex_emit(lx, SWIFT_TOK_OPERATOR, p, j);
                return;
            }
        }
        size_t j = p + 1;
        while (j < s.len && is_op_char(s.ptr[j])) {
            // `//` or `/*` starts a comment, not more operator.
            if (s.ptr[j] == '/' && j + 1 < s.len && (s.ptr[j + 1] == '/' || s.ptr[j + 1] == '*')) break;
            j++;
        }
        lex_emit(lx, SWIFT_TOK_OPERATOR, p, j);
        return;
    }
    lex_emit(lx, SWIFT_TOK_PUNCT, p, p + 1);
}

SwiftLexResult swift_lex_checked(StrView src) {
    Lexer lx;
    memset(&lx, 0, sizeof lx);
    lx.s = src;
    if (src.len >= 2 && src.ptr[0] == '#' && src.ptr[1] == '!') {
        size_t e = sv_find_char(src, '\n', 0);
        if (e == SV_NPOS) e = src.len;
        lex_emit(&lx, SWIFT_TOK_COMMENT, 0, e);
    }
    while (lx.i < src.len) lex_next(&lx);
    SwiftLexResult r;
    r.toks = lx.out;
    r.error = lx.error;
    r.error_line = lx.error_line;
    return r;
}

void swift_lex_result_free(SwiftLexResult *result) {
    array_free(&result->toks);
    str_free(&result->error);
    result->error_line = 0;
}

SwiftTokenList swift_lex(StrView src) {
    SwiftLexResult r = swift_lex_checked(src);
    str_free(&r.error);
    return r.toks;
}

// --- The formatter ---------------------------------------------------------------------------

static bool is_p(const SwiftToken *t, const char *s) { return t->kind == SWIFT_TOK_PUNCT && sv_eq_cstr(t->text, s); }
static bool is_kw(const SwiftToken *t, const char *s) { return t->kind == SWIFT_TOK_KEYWORD && sv_eq_cstr(t->text, s); }
static bool is_comment(const SwiftToken *t) { return t->kind == SWIFT_TOK_COMMENT || t->kind == SWIFT_TOK_DOC_COMMENT; }
static bool is_opener(const SwiftToken *t) { return is_p(t, "(") || is_p(t, "[") || is_p(t, "{"); }
static bool is_closer(const SwiftToken *t) { return is_p(t, ")") || is_p(t, "]") || is_p(t, "}"); }

// Binary operators whose spacing is normalised (both sides written tight -> one space each).
static bool spaceable(StrView op) {
    static const char *const k[] = {
        "=",  "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=", "<<=", ">>=", "==", "!=", "===", "!==",
        "<=", ">=", "&&", "||", "??", "->", "+",  "-",  "*",  "%",
    };
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++) {
        if (sv_eq_cstr(op, k[i])) return true;
    }
    return false;
}

typedef enum OpRole { ROLE_BINARY, ROLE_PREFIX, ROLE_POSTFIX } OpRole;

static OpRole role_in(StrView s, const SwiftToken *t) {
    const bool l = left_bound_at(s, t->offset);
    const size_t after = t->offset + t->text.len;
    bool r = right_bound_at(s, after);
    // Swift: an operator followed by `.` with no space before it is postfix.
    if (l && after < s.len && s.ptr[after] == '.') r = false;
    // A comment after the operator counts as whitespace.
    if (r && (at_is(s, after, "//") || at_is(s, after, "/*"))) r = false;
    if (l && t->offset >= 2 && at_is(s, t->offset - 2, "*/")) {
        // `/* c */+x`: a comment before counts as whitespace
        return r ? ROLE_PREFIX : ROLE_BINARY;
    }
    if (l == r) return ROLE_BINARY;
    return l ? ROLE_POSTFIX : ROLE_PREFIX;
}

static size_t leading_ws_len(StrView line) {
    size_t i = 0;
    while (i < line.len && (line.ptr[i] == ' ' || line.ptr[i] == '\t')) i++;
    return i;
}

// Appends each line of `text` after the first with `delta` columns of leading blanks added (or removed).
static void shift_lines(Str *out, StrView text, int delta, bool strip_trailing) {
    size_t start = 0;
    bool first = true;
    while (start <= text.len) {
        size_t nl = sv_find_char(text, '\n', start);
        const bool last = nl == SV_NPOS;
        if (last) nl = text.len;
        StrView line = sv_sub(text, start, nl - start);
        if (strip_trailing) {
            while (line.len && (line.ptr[line.len - 1] == ' ' || line.ptr[line.len - 1] == '\t' ||
                                line.ptr[line.len - 1] == '\r')) {
                line.len--;
            }
        }
        if (!first && delta != 0 && line.len) {
            if (delta > 0) {
                for (int k = 0; k < delta; k++) str_push(out, ' ');
            } else {
                size_t drop = 0;
                while (drop < (size_t)-delta && drop < line.len && (line.ptr[drop] == ' ' || line.ptr[drop] == '\t')) {
                    drop++;
                }
                line = sv_tail(line, drop);
            }
        }
        str_append(out, line);
        if (last) break;
        str_push(out, '\n');
        start = nl + 1;
        first = false;
    }
}

// Whether shifting a multi-line string's later lines by `delta` keeps its value: every line
// after the first starts with spaces only (no tab to mix with) and, when moving left, has at
// least -delta of them (or is blank).
static bool string_shiftable(StrView text, int delta) {
    size_t start = sv_find_char(text, '\n', 0);
    if (start == SV_NPOS) return true;
    start++;
    while (start <= text.len) {
        size_t nl = sv_find_char(text, '\n', start);
        if (nl == SV_NPOS) nl = text.len;
        const StrView line = sv_sub(text, start, nl - start);
        const size_t ws = leading_ws_len(line);
        for (size_t k = 0; k < ws; k++) {
            if (line.ptr[k] == '\t') return false;
        }
        if (delta < 0 && ws < line.len && ws < (size_t)-delta) return false;
        if (nl == text.len) break;
        start = nl + 1;
    }
    return true;
}

// A token's text for the round-trip comparison: a multi-line literal or comment with each
// line's leading (and a comment's trailing) blanks dropped.
static void normal_text(const SwiftToken *t, Str *out) {
    str_clear(out);
    if (t->line == t->end_line) {
        str_append(out, t->text);
        return;
    }
    size_t start = 0;
    while (start <= t->text.len) {
        size_t nl = sv_find_char(t->text, '\n', start);
        if (nl == SV_NPOS) nl = t->text.len;
        StrView line = sv_sub(t->text, start, nl - start);
        line = sv_tail(line, leading_ws_len(line));
        if (is_comment(t)) {
            while (line.len && (line.ptr[line.len - 1] == ' ' || line.ptr[line.len - 1] == '\t' ||
                                line.ptr[line.len - 1] == '\r')) {
                line.len--;
            }
        }
        str_append(out, line);
        str_push(out, '\n');
        if (nl == t->text.len) break;
        start = nl + 1;
    }
}

typedef struct Open {
    char ch;
    int base;        // the indentation (columns) of the line the bracket's content is relative to
    bool is_switch;  // a switch's `{`: its case labels sit at `base`
    bool hanging;    // a ( or [ with arguments after it on its own line: later lines may align to them
    int delta;       // how far its line moved (new minus old indentation, columns)
} Open;

typedef ARRAY(Open) OpenStack;
typedef ARRAY(OpenStack) OpenStackList;

typedef struct Formatter {
    StrView src;
    SwiftFormatOptions opts;
    SwiftTokenList toks;
    IntArray indent;  // per line: the new indentation in columns, or -1 to keep the line as is
} Formatter;

// The columns of blanks before `t` on its line when they are all spaces and nothing else
// precedes it, else -1.
static int old_indent(const Formatter *f, const SwiftToken *t) {
    const size_t line_start = t->offset - (size_t)t->col;
    for (size_t k = line_start; k < t->offset; k++) {
        if (f->src.ptr[k] != ' ') return -1;
    }
    return (int)(t->offset - line_start);
}

// Whether `t` is a binary operator by Swift's whitespace rule.
static bool binary_op(const Formatter *f, const SwiftToken *t) {
    return t->kind == SWIFT_TOK_OPERATOR && role_in(f->src, t) == ROLE_BINARY;
}

// Whether a line starting with `first` continues the statement whose previous line ended with
// `last` (NULL after a directive or at the start).
static bool continues(const Formatter *f, const SwiftToken *first, const SwiftToken *last, bool last_line_case,
                      const OpenStack *stack) {
    if (stack->len && array_last(stack).ch != '{') return false;  // inside ( or [: their own level
    if (!last) return false;
    if (is_p(last, "{") || is_kw(last, "in") || last_line_case) return false;
    if (is_closer(first)) return false;
    if (is_p(first, ".") || is_kw(first, "where")) return true;
    if (first->kind == SWIFT_TOK_OPERATOR && binary_op(f, first)) return true;
    if (is_p(first, ":")) return true;
    if (is_p(last, ",") || is_p(last, ":") || is_kw(last, "where")) return true;
    if (last->kind == SWIFT_TOK_OPERATOR && binary_op(f, last)) return true;
    return false;
}

static void stack_copy(OpenStack *dst, const OpenStack *src) {
    array_clear(dst);
    for (size_t i = 0; i < src->len; i++) array_push(dst, src->items[i]);
}

static bool directive_word_is(StrView d, const char *w) {
    const size_t n = strlen(w);
    return d.len >= n + 1 && memcmp(d.ptr + 1, w, n) == 0 &&
           (d.len == n + 1 || !is_ident_char((unsigned char)d.ptr[n + 1]));
}

static bool case_label(const SwiftToken *code) {
    return is_kw(code, "case") || is_kw(code, "default") ||
           (code->kind == SWIFT_TOK_ATTRIBUTE && sv_eq_cstr(code->text, "@unknown"));
}

static bool fmt_indent(Formatter *f, SwiftFormatResult *r) {
    const SwiftToken *toks = f->toks.items;
    const size_t ntoks = f->toks.len;
    int nlines = 1;
    for (size_t k = 0; k < ntoks; k++) {
        if (toks[k].end_line + 2 > nlines) nlines = toks[k].end_line + 2;
    }
    array_resize(&f->indent, (size_t)nlines);
    for (size_t k = 0; k < f->indent.len; k++) f->indent.items[k] = -1;
    OpenStack stack = ARRAY_INIT;
    OpenStackList pp_saved = ARRAY_INIT;  // the stack at each open #if
    IntArray pp_indent = ARRAY_INIT;      // and the #if line's indentation
    int stmt_indent = 0;                  // the indentation of the current statement's first line
    const SwiftToken *last_code = NULL;   // the last code token of the previous code line
    bool last_line_case = false;          // the previous code line was a case label
    int switch_depth = -1;                // a `switch` seen at this stack depth awaits its `{`
    bool ok = true;
    size_t k = 0;
    while (k < ntoks) {
        const SwiftToken *first = &toks[k];
        if (first->kind == SWIFT_TOK_NEWLINE) {
            k++;
            continue;
        }
        const size_t line = (size_t)first->line;
        // The tokens of this line: [k, e).
        size_t e = k;
        while (e < ntoks && toks[e].kind != SWIFT_TOK_NEWLINE) e++;
        const int unit = f->opts.indent;
        const int content = stack.len ? array_last(&stack).base + unit : 0;
        if (first->kind == SWIFT_TOK_DIRECTIVE) {
            const StrView d = first->text;
            if (directive_word_is(d, "if")) {
                OpenStack saved = ARRAY_INIT;
                stack_copy(&saved, &stack);
                array_push(&pp_saved, saved);
                array_push(&pp_indent, content);
                f->indent.items[line] = content;
            } else if (directive_word_is(d, "elseif") || directive_word_is(d, "else")) {
                if (pp_saved.len) stack_copy(&stack, &array_last(&pp_saved));
                f->indent.items[line] = pp_indent.len ? array_last(&pp_indent) : content;
            } else if (directive_word_is(d, "endif")) {
                f->indent.items[line] = pp_indent.len ? array_last(&pp_indent) : content;
                if (pp_saved.len) {
                    OpenStack gone = array_pop(&pp_saved);
                    array_free(&gone);
                }
                if (pp_indent.len) pp_indent.len--;
            } else {
                f->indent.items[line] = content;
            }
            last_code = NULL;
            last_line_case = false;
            k = e;
            continue;
        }
        bool only_comments = true;
        for (size_t q = k; q < e; q++) {
            if (!is_comment(&toks[q])) only_comments = false;
        }
        if (only_comments) {
            f->indent.items[line] = content + (continues(f, first, last_code, last_line_case, &stack) ? unit : 0);
            k = e;
            continue;
        }
        // The first code token (a line may start with a block comment).
        size_t fc = k;
        while (fc < e && is_comment(&toks[fc])) fc++;
        const SwiftToken *code = &toks[fc];
        int ind;
        bool cont = false;
        if (is_closer(code)) {
            ind = stack.len ? array_last(&stack).base : 0;
        } else if (stack.len && array_last(&stack).is_switch && case_label(code)) {
            ind = array_last(&stack).base;
        } else {
            cont = continues(f, code, last_code, last_line_case, &stack);
            ind = content + (cont ? unit : 0);
            // An argument aligned under a hanging ( or [ keeps its alignment (moved with its line).
            if (stack.len && array_last(&stack).hanging) {
                const int old_cols = old_indent(f, code);
                if (old_cols >= 0 && old_cols + array_last(&stack).delta > ind) ind = old_cols + array_last(&stack).delta;
            }
        }
        f->indent.items[line] = ind;
        if (!cont) stmt_indent = ind;
        // The last code token of the line.
        size_t lc = e;
        while (lc > k && is_comment(&toks[lc - 1])) lc--;
        // A `{` ending a continued header (a multi-line condition) holds a body one level inside
        // the statement's first line; a chain's or an expression's `{` one inside its own line.
        const bool header_brace = cont && !is_p(code, ".") && !is_p(code, "{") && lc > k && is_p(&toks[lc - 1], "{");
        const bool in_switch = stack.len && array_last(&stack).is_switch;
        // Walk the line's tokens.
        for (size_t q = k; q < e; q++) {
            const SwiftToken *t = &toks[q];
            if (is_kw(t, "switch")) switch_depth = (int)stack.len;
            if (is_opener(t)) {
                Open o = {t->text.ptr[0], ind, false, false, 0};
                if (t->text.ptr[0] != '{' && q + 1 < e && !is_comment(&toks[q + 1])) {
                    o.hanging = true;
                    const int old_cols = old_indent(f, code);
                    o.delta = old_cols >= 0 ? ind - old_cols : 0;
                }
                if (t->text.ptr[0] == '{') {
                    if (header_brace && q == lc - 1) o.base = stmt_indent;
                    if (switch_depth == (int)stack.len) {
                        o.is_switch = true;
                        switch_depth = -1;
                    }
                }
                array_push(&stack, o);
            } else if (is_closer(t)) {
                const char want = t->text.ptr[0] == ')' ? '(' : t->text.ptr[0] == ']' ? '[' : '{';
                if (!stack.len || array_last(&stack).ch != want) {
                    str_set(&r->error, SV_LIT("unbalanced `"));
                    str_append(&r->error, t->text);
                    str_append_cstr(&r->error, "`: not formatted");
                    r->error_line = t->line + 1;
                    ok = false;
                    goto done;
                }
                stack.len--;
                if (switch_depth > (int)stack.len) switch_depth = -1;
            }
        }
        last_code = lc > k ? &toks[lc - 1] : NULL;
        last_line_case = in_switch && case_label(code);
        k = e;
    }
    if (stack.len) {
        str_clear(&r->error);
        str_appendf(&r->error, "unclosed `%c`: not formatted", array_last(&stack).ch);
        ok = false;
    }
done:
    array_free(&stack);
    for (size_t i = 0; i < pp_saved.len; i++) array_free(&pp_saved.items[i]);
    array_free(&pp_saved);
    array_free(&pp_indent);
    return ok;
}

static bool colon_wants_space(const Formatter *f, const SwiftToken *colon, const SwiftToken *b) {
    if (!(b->kind == SWIFT_TOK_IDENTIFIER || b->kind == SWIFT_TOK_KEYWORD || b->kind == SWIFT_TOK_NUMBER ||
          b->kind == SWIFT_TOK_STRING || b->kind == SWIFT_TOK_ATTRIBUTE || is_p(b, "[") || is_p(b, "("))) {
        return false;
    }
    // A compound name (f(_:x:), #selector(f(a:b:))): the word after the colon ends in another colon.
    const size_t after = b->offset + b->text.len;
    if ((b->kind == SWIFT_TOK_IDENTIFIER || b->kind == SWIFT_TOK_KEYWORD) && after < f->src.len &&
        f->src.ptr[after] == ':') {
        return false;
    }
    // `_:` is a compound name's unlabelled slot.
    if (colon->offset >= 1 && f->src.ptr[colon->offset - 1] == '_' &&
        (colon->offset < 2 || !is_ident_char((unsigned char)f->src.ptr[colon->offset - 2]))) {
        return false;
    }
    return true;
}

// The gap to write between tokens a and b on the same line, written as `gap`.
static StrView fmt_gap(const Formatter *f, const SwiftToken *a, const SwiftToken *b, StrView gap) {
    const StrView space = SV_LIT(" ");
    const StrView none = SV_LIT("");
    const StrView one = gap.len == 0 ? none : space;
    if (is_comment(b)) return gap.len == 0 ? space : gap;
    if (is_comment(a)) return one;
    if (b->kind == SWIFT_TOK_OPERATOR && spaceable(b->text)) {
        const OpRole role = role_in(f->src, b);
        if (role == ROLE_BINARY && gap.len == 0 && left_bound_at(f->src, b->offset)) return space;
        return one;
    }
    if (a->kind == SWIFT_TOK_OPERATOR && spaceable(a->text)) {
        const OpRole role = role_in(f->src, a);
        if (role == ROLE_BINARY && gap.len == 0 && right_bound_at(f->src, a->offset + a->text.len)) return space;
        return one;
    }
    if (is_p(b, ",") || is_p(b, ";")) return none;
    if (is_p(a, "(") || is_p(a, "[")) return none;
    if (is_p(b, ")") || is_p(b, "]")) return is_p(a, ",") ? one : none;
    if (is_p(a, ",")) return space;
    if (is_p(b, "{") && gap.len == 0 && !is_opener(a) && !is_p(a, ".") && a->kind != SWIFT_TOK_OPERATOR &&
        !(a->kind == SWIFT_TOK_PUNCT && sv_eq_cstr(a->text, "\\"))) {
        return space;
    }
    if (is_p(a, ":") && gap.len == 0 && colon_wants_space(f, a, b)) return space;
    if (is_p(a, "}") && gap.len == 0 && (b->kind == SWIFT_TOK_KEYWORD || b->kind == SWIFT_TOK_IDENTIFIER)) return space;
    return one;
}

static void fmt_emit(const Formatter *f, Str *out) {
    const SwiftToken *toks = f->toks.items;
    const size_t ntoks = f->toks.len;
    str_reserve(out, f->src.len + f->src.len / 8);
    size_t k = 0;
    while (k < ntoks) {
        const SwiftToken *first = &toks[k];
        if (first->kind == SWIFT_TOK_NEWLINE) {
            // A blank line.
            str_push(out, '\n');
            k++;
            continue;
        }
        const int lvl = f->indent.items[(size_t)first->line];
        // The line's original start.
        const size_t line_start = first->offset - (size_t)first->col;
        const StrView prefix = sv_sub(f->src, line_start, first->offset - line_start);
        const int old_width = (int)leading_ws_len(prefix);
        int lead_len;
        if (lvl < 0) {
            str_append(out, prefix);
            lead_len = (int)prefix.len;
        } else {
            for (int c = 0; c < lvl; c++) str_push(out, ' ');
            lead_len = lvl;
        }
        const int delta = lead_len - old_width;
        size_t q = k;
        for (; q < ntoks && toks[q].kind != SWIFT_TOK_NEWLINE; q++) {
            const SwiftToken *t = &toks[q];
            if (q > k) {
                const SwiftToken *p = &toks[q - 1];
                const size_t pe = p->offset + p->text.len;
                str_append(out, fmt_gap(f, p, t, sv_sub(f->src, pe, t->offset - pe)));
            }
            if (t->line != t->end_line) {
                if (t->kind == SWIFT_TOK_STRING) {
                    if (string_shiftable(t->text, delta)) {
                        shift_lines(out, t->text, delta, false);
                    } else {
                        str_append(out, t->text);
                    }
                } else if (is_comment(t)) {
                    shift_lines(out, t->text, delta, true);
                } else {
                    str_append(out, t->text);
                }
            } else {
                str_append(out, t->text);
            }
        }
        while (out->len && (out->ptr[out->len - 1] == ' ' || out->ptr[out->len - 1] == '\t')) str_truncate(out, out->len - 1);
        if (q < ntoks) {
            str_push(out, '\n');
            q++;
        }
        k = q;
    }
    // One newline at the end, no trailing blank lines.
    while (out->len && (out->ptr[out->len - 1] == '\n' || out->ptr[out->len - 1] == ' ' || out->ptr[out->len - 1] == '\t')) {
        str_truncate(out, out->len - 1);
    }
    if (out->len) str_push(out, '\n');
}

typedef ARRAY(const SwiftToken *) TokPtrArray;

static void fmt_run(Formatter *f, SwiftFormatResult *r) {
    SwiftLexResult lr = swift_lex_checked(f->src);
    if (lr.error.len) {
        str_set(&r->error, str_view(&lr.error));
        r->error_line = lr.error_line + 1;
        swift_lex_result_free(&lr);
        return;
    }
    str_free(&lr.error);
    f->toks = lr.toks;
    if (!fmt_indent(f, r)) return;
    Str out = STR_INIT;
    fmt_emit(f, &out);
    // Verify: the same tokens, and every operator in the same role.
    const StrView outv = str_view(&out);
    SwiftLexResult again = swift_lex_checked(outv);
    TokPtrArray a = ARRAY_INIT, b = ARRAY_INIT;
    Str na = STR_INIT, nb = STR_INIT;
    if (again.error.len) {
        str_set(&r->error, SV_LIT("internal error: the formatted text does not lex ("));
        str_append(&r->error, str_view(&again.error));
        str_push(&r->error, ')');
        r->error_line = again.error_line + 1;
        goto done;
    }
    for (size_t k = 0; k < f->toks.len; k++) {
        if (f->toks.items[k].kind != SWIFT_TOK_NEWLINE) array_push(&a, &f->toks.items[k]);
    }
    for (size_t k = 0; k < again.toks.len; k++) {
        if (again.toks.items[k].kind != SWIFT_TOK_NEWLINE) array_push(&b, &again.toks.items[k]);
    }
    if (a.len != b.len) {
        str_set(&r->error, SV_LIT("internal error: formatting changed the tokens"));
        goto done;
    }
    for (size_t k = 0; k < a.len; k++) {
        normal_text(a.items[k], &na);
        normal_text(b.items[k], &nb);
        if (a.items[k]->kind != b.items[k]->kind || !sv_eq(str_view(&na), str_view(&nb))) {
            const StrView head = sv_sub(a.items[k]->text, 0, 40);
            str_set(&r->error, SV_LIT("internal error: formatting changed `"));
            str_append(&r->error, head);
            str_push(&r->error, '`');
            r->error_line = a.items[k]->line + 1;
            goto done;
        }
        if (a.items[k]->kind == SWIFT_TOK_OPERATOR && role_in(f->src, a.items[k]) != role_in(outv, b.items[k])) {
            str_set(&r->error, SV_LIT("internal error: formatting changed how `"));
            str_append(&r->error, a.items[k]->text);
            str_append_cstr(&r->error, "` reads");
            r->error_line = a.items[k]->line + 1;
            goto done;
        }
    }
    r->ok = true;
    str_free(&r->text);
    r->text = out;
    out = (Str)STR_INIT;
done:
    str_free(&na);
    str_free(&nb);
    array_free(&a);
    array_free(&b);
    swift_lex_result_free(&again);
    str_free(&out);
}

SwiftFormatResult swift_format_source(StrView src, const SwiftFormatOptions *options) {
    SwiftFormatResult r;
    memset(&r, 0, sizeof r);
    r.text = str_from(src);
    Formatter f;
    memset(&f, 0, sizeof f);
    f.src = src;
    f.opts = options ? *options : (SwiftFormatOptions)SWIFT_FORMAT_OPTIONS_INIT;
    if (f.opts.indent <= 0 || f.opts.indent > 16) f.opts.indent = 4;
    fmt_run(&f, &r);
    array_free(&f.toks);
    array_free(&f.indent);
    return r;
}

void swift_format_result_free(SwiftFormatResult *result) {
    str_free(&result->text);
    str_free(&result->error);
    result->ok = false;
    result->error_line = 0;
}
