// The Dart formatter's lexer: dart_format_internal.h.
//
// A string literal becomes one or more DT_STRING pieces with the
// interpolated expressions' own tokens between them (`${` ... `}`); a
// simple `$name` interpolation stays inside its piece. `>` is always its
// own token, so the parser can close nested type argument lists; it joins
// `>` `>` / `>` `=` back into operators where they are adjacent.
#include "dart_format_internal.h"

#include <string.h>

typedef struct StringMode {
    char quote;
    bool multiline, raw;
    uint32_t braces;  // unclosed `{` inside the current interpolation
} StringMode;

typedef struct Lexer {
    DartSource *src;
    const char *s;
    uint32_t n, i;
    uint32_t line;
    uint32_t pending_comments;  // index of the first comment not yet attached
    uint32_t lines;             // newlines since the last token/comment
    ARRAY(StringMode) modes;
} Lexer;

static bool fail(Lexer *lx, const char *msg) {
    if (!lx->src->error.len) {
        str_set(&lx->src->error, sv_from_cstr(msg));
        lx->src->error_line = lx->line + 1;
    }
    return false;
}

static bool is_ident_start(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '$' || c >= 0x80;
}
static bool is_ident_char(unsigned char c) { return is_ident_start(c) || (c >= '0' && c <= '9'); }
static bool is_digit(unsigned char c) { return c >= '0' && c <= '9'; }

static void push_tok(Lexer *lx, uint8_t kind, uint8_t flags, uint32_t start, uint32_t end, uint32_t line) {
    DartTok t = {0};
    t.kind = kind;
    t.flags = flags;
    t.start = start;
    t.end = end;
    t.line = line;
    t.comments = lx->pending_comments;
    t.ncomments = (uint32_t)lx->src->comments.len - lx->pending_comments;
    t.lines_before = lx->lines;
    lx->pending_comments = (uint32_t)lx->src->comments.len;
    lx->lines = 0;
    array_push(&lx->src->toks, t);
}

// Whitespace and comments up to the next token.
static bool skip_trivia(Lexer *lx) {
    while (lx->i < lx->n) {
        char c = lx->s[lx->i];
        if (c == '\n') {
            lx->line++;
            lx->lines++;
            lx->i++;
        } else if (c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v') {
            lx->i++;
        } else if (c == '/' && lx->i + 1 < lx->n && lx->s[lx->i + 1] == '/') {
            uint32_t start = lx->i;
            while (lx->i < lx->n && lx->s[lx->i] != '\n') lx->i++;
            uint32_t end = lx->i;
            while (end > start && (lx->s[end - 1] == '\r' || lx->s[end - 1] == ' ' || lx->s[end - 1] == '\t')) end--;
            DartComment cm = {start, end, lx->lines, true};
            array_push(&lx->src->comments, cm);
            lx->lines = 0;
        } else if (c == '/' && lx->i + 1 < lx->n && lx->s[lx->i + 1] == '*') {
            uint32_t start = lx->i, depth = 0;
            uint32_t start_lines = lx->lines;
            while (lx->i < lx->n) {
                if (lx->s[lx->i] == '/' && lx->i + 1 < lx->n && lx->s[lx->i + 1] == '*') {
                    depth++;
                    lx->i += 2;
                } else if (lx->s[lx->i] == '*' && lx->i + 1 < lx->n && lx->s[lx->i + 1] == '/') {
                    depth--;
                    lx->i += 2;
                    if (!depth) break;
                } else {
                    if (lx->s[lx->i] == '\n') lx->line++;
                    lx->i++;
                }
            }
            if (depth) return fail(lx, "unterminated comment");
            DartComment cm = {start, lx->i, start_lines, false};
            array_push(&lx->src->comments, cm);
            lx->lines = 0;
        } else {
            break;
        }
    }
    return true;
}

// Lexes string text from lx->i (just past the opening quote, or just past an
// interpolation's `}`) to the closing quote or the next `${`.
static bool lex_string_body(Lexer *lx, uint32_t start, uint32_t start_line, uint8_t flags) {
    StringMode *m = &array_last(&lx->modes);
    char q = m->quote;
    while (lx->i < lx->n) {
        char c = lx->s[lx->i];
        if (c == '\\' && !m->raw) {
            if (lx->i + 1 < lx->n && lx->s[lx->i + 1] == '\n') lx->line++;
            lx->i += 2;
            continue;
        }
        if (c == '\n') {
            if (!m->multiline) return fail(lx, "unterminated string");
            lx->line++;
            lx->i++;
            continue;
        }
        if (c == q) {
            if (!m->multiline) {
                lx->i++;
                push_tok(lx, DT_STRING, (uint8_t)(flags | DT_STR_CLOSE), start, lx->i, start_line);
                lx->modes.len--;
                return true;
            }
            if (lx->i + 2 < lx->n && lx->s[lx->i + 1] == q && lx->s[lx->i + 2] == q) {
                lx->i += 3;
                push_tok(lx, DT_STRING, (uint8_t)(flags | DT_STR_CLOSE | DT_STR_MULTILINE), start, lx->i, start_line);
                lx->modes.len--;
                return true;
            }
            lx->i++;
            continue;
        }
        if (c == '$' && !m->raw && lx->i + 1 < lx->n && lx->s[lx->i + 1] == '{') {
            push_tok(lx, DT_STRING, (uint8_t)(flags | (m->multiline ? DT_STR_MULTILINE : 0)), start, lx->i, start_line);
            push_tok(lx, DT_INTERP_OPEN, 0, lx->i, lx->i + 2, lx->line);
            lx->i += 2;
            m->braces = 0;
            // Mark this mode as being inside an interpolation: the next
            // unmatched `}` resumes the string.
            StringMode inner = {0, false, false, 0};
            array_push(&lx->modes, inner);
            return true;
        }
        lx->i++;
    }
    return fail(lx, "unterminated string");
}

static const char *const kOps[] = {
    "...?", "...", "?..", "<<=", "~/=", "?" "?=", "&&=", "||=", "==", "!=", "<=", "&&", "||", "++",
    "--",   "+=",   "-=",  "*=",  "/=",  "%=",  "&=",  "|=",  "^=",  "=>", "??", "?.", "..", "~/", "<<",
    NULL};

bool dart_lex(DartSource *src) {
    Lexer lx = {0};
    lx.src = src;
    lx.s = src->text.ptr;
    lx.n = (uint32_t)src->text.len;
    // A byte-order mark.
    if (lx.n >= 3 && (unsigned char)lx.s[0] == 0xEF && (unsigned char)lx.s[1] == 0xBB && (unsigned char)lx.s[2] == 0xBF)
        lx.i = 3;
    if (lx.i + 1 < lx.n && lx.s[lx.i] == '#' && lx.s[lx.i + 1] == '!') {
        uint32_t start = lx.i;
        while (lx.i < lx.n && lx.s[lx.i] != '\n') lx.i++;
        push_tok(&lx, DT_SCRIPT, 0, start, lx.i, 0);
    }
    for (;;) {
        if (!skip_trivia(&lx)) goto failed;
        if (lx.i >= lx.n) break;
        uint32_t start = lx.i;
        unsigned char c = (unsigned char)lx.s[lx.i];
        // Strings, including the raw prefix.
        bool raw = (c == 'r' && lx.i + 1 < lx.n && (lx.s[lx.i + 1] == '\'' || lx.s[lx.i + 1] == '"'));
        if (raw || c == '\'' || c == '"') {
            uint32_t q = raw ? lx.i + 1 : lx.i;
            char quote = lx.s[q];
            bool multi = q + 2 < lx.n && lx.s[q + 1] == quote && lx.s[q + 2] == quote;
            lx.i = q + (multi ? 3u : 1u);
            StringMode m = {quote, multi, raw, 0};
            array_push(&lx.modes, m);
            uint8_t flags = (uint8_t)(DT_STR_OPEN | (raw ? DT_STR_RAW : 0) | (multi ? DT_STR_MULTILINE : 0));
            if (!lex_string_body(&lx, start, lx.line, flags)) goto failed;
            continue;
        }
        if (is_ident_start(c)) {
            while (lx.i < lx.n && is_ident_char((unsigned char)lx.s[lx.i])) lx.i++;
            push_tok(&lx, DT_IDENT, 0, start, lx.i, lx.line);
            continue;
        }
        if (is_digit(c) || (c == '.' && lx.i + 1 < lx.n && is_digit((unsigned char)lx.s[lx.i + 1]))) {
            if (c == '0' && lx.i + 1 < lx.n && (lx.s[lx.i + 1] == 'x' || lx.s[lx.i + 1] == 'X')) {
                lx.i += 2;
                while (lx.i < lx.n && (is_ident_char((unsigned char)lx.s[lx.i]))) lx.i++;
            } else {
                while (lx.i < lx.n && (is_digit((unsigned char)lx.s[lx.i]) || lx.s[lx.i] == '_')) lx.i++;
                if (lx.i + 1 < lx.n && lx.s[lx.i] == '.' && is_digit((unsigned char)lx.s[lx.i + 1])) {
                    lx.i++;
                    while (lx.i < lx.n && (is_digit((unsigned char)lx.s[lx.i]) || lx.s[lx.i] == '_')) lx.i++;
                }
                if (lx.i < lx.n && (lx.s[lx.i] == 'e' || lx.s[lx.i] == 'E')) {
                    uint32_t j = lx.i + 1;
                    if (j < lx.n && (lx.s[j] == '+' || lx.s[j] == '-')) j++;
                    if (j < lx.n && is_digit((unsigned char)lx.s[j])) {
                        lx.i = j;
                        while (lx.i < lx.n && (is_digit((unsigned char)lx.s[lx.i]) || lx.s[lx.i] == '_')) lx.i++;
                    }
                }
            }
            push_tok(&lx, DT_NUMBER, 0, start, lx.i, lx.line);
            continue;
        }
        // Braces: an interpolation ends at its unmatched `}`.
        if (c == '{' || c == '}') {
            if (lx.modes.len && array_last(&lx.modes).quote == 0) {
                StringMode *m = &array_last(&lx.modes);
                if (c == '{') {
                    m->braces++;
                } else if (m->braces == 0) {
                    lx.i++;
                    push_tok(&lx, DT_INTERP_CLOSE, 0, start, lx.i, lx.line);
                    lx.modes.len--;
                    if (!lex_string_body(&lx, lx.i, lx.line, 0)) goto failed;
                    continue;
                } else {
                    m->braces--;
                }
            }
            lx.i++;
            push_tok(&lx, DT_OP, 0, start, lx.i, lx.line);
            continue;
        }
        size_t len = 1;
        for (const char *const *op = kOps; *op; op++) {
            size_t k = strlen(*op);
            if (lx.i + k <= lx.n && !memcmp(lx.s + lx.i, *op, k)) {
                len = k;
                break;
            }
        }
        if (len == 1 && !strchr("()[]<>=!~?:;,.+-*/%&|^@#", (int)c))
            if (!fail(&lx, "unexpected character")) goto failed;
        lx.i += (uint32_t)len;
        push_tok(&lx, DT_OP, 0, start, lx.i, lx.line);
    }
    if (lx.modes.len) {
        fail(&lx, "unterminated string interpolation");
        goto failed;
    }
    push_tok(&lx, DT_EOF, 0, lx.n, lx.n, lx.line);
    array_free(&lx.modes);
    return true;
failed:
    array_free(&lx.modes);
    return false;
}

void dart_source_free(DartSource *src) {
    array_free(&src->toks);
    array_free(&src->comments);
    str_free(&src->error);
}
