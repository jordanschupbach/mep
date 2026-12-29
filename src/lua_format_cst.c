// The Lua formatter's lexer and parser (see lua_format_cst.h). The token
// rules and tree shapes follow full-moon 2.0, the parser StyLua 2.3.1
// formats with, since StyLua's layout depends on them: whitespace tokens are
// a run of spaces/tabs plus at most one newline, trailing trivia stops after
// the first newline, `break` is a block's last statement, binary operators
// nest by precedence climbing.
#include "lua_format_cst.h"

#include <setjmp.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "lua_format_walk.h"

static void append_repeat(Str *out, char c, int n) {
    for (int i = 0; i < n; i++) str_push(out, c);
}

bool lf_token_is_trivia(const LfToken *t) {
    return t->type == LF_TT_WHITESPACE || t->type == LF_TT_SINGLE_LINE_COMMENT || t->type == LF_TT_MULTI_LINE_COMMENT ||
           t->type == LF_TT_SHEBANG;
}

bool lf_token_is_comment(const LfToken *t) {
    return t->type == LF_TT_SINGLE_LINE_COMMENT || t->type == LF_TT_MULTI_LINE_COMMENT;
}

bool lf_token_is_symbol(const LfToken *t, const char *s) {
    return t->type == LF_TT_SYMBOL && sv_eq_cstr(t->text, s);
}

void lf_append_token_text(Str *out, const LfToken *t) {
    switch (t->type) {
    case LF_TT_EOF:
        return;
    case LF_TT_SINGLE_LINE_COMMENT:
        str_append_cstr(out, "--");
        str_append(out, t->text);
        return;
    case LF_TT_MULTI_LINE_COMMENT:
        str_append_cstr(out, "--[");
        append_repeat(out, '=', t->blocks);
        str_push(out, '[');
        str_append(out, t->text);
        str_push(out, ']');
        append_repeat(out, '=', t->blocks);
        str_push(out, ']');
        return;
    case LF_TT_STRING:
        if (t->quote == '[') {
            str_push(out, '[');
            append_repeat(out, '=', t->blocks);
            str_push(out, '[');
            str_append(out, t->text);
            str_push(out, ']');
            append_repeat(out, '=', t->blocks);
            str_push(out, ']');
        } else {
            str_push(out, t->quote);
            str_append(out, t->text);
            str_push(out, t->quote);
        }
        return;
    default:
        str_append(out, t->text);
        return;
    }
}

size_t lf_token_text_len(const LfToken *t) {
    const size_t blocks = t->blocks > 0 ? (size_t)t->blocks : 0;
    switch (t->type) {
    case LF_TT_EOF:
        return 0;
    case LF_TT_SINGLE_LINE_COMMENT:
        return 2 + t->text.len;
    case LF_TT_MULTI_LINE_COMMENT:
        return 6 + 2 * blocks + t->text.len;
    case LF_TT_STRING:
        if (t->quote == '[') return 4 + 2 * blocks + t->text.len;
        return 2 + t->text.len;
    default:
        return t->text.len;
    }
}

bool lf_suffix_is_call(const LfSuffix *s) { return s->kind != LF_SUFFIX_INDEX; }

// ---- lexer --------------------------------------------------------------------

static bool is_ident_start(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
static bool is_digit(char c) { return c >= '0' && c <= '9'; }
static bool is_hex(char c) { return is_digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }

static const char *const kKeywords[] = {"and",    "break",  "do",   "else", "elseif", "end",   "false", "for",
                                        "function", "goto", "if",   "in",   "local",  "nil",   "not",   "or",
                                        "repeat", "return", "then", "true", "until",  "while"};

static bool is_keyword(StrView s) {
    for (size_t i = 0; i < sizeof kKeywords / sizeof kKeywords[0]; i++)
        if (sv_eq_cstr(s, kKeywords[i])) return true;
    return false;
}

typedef struct Lexer {
    Arena *arena;
    StrView s;
    size_t pos;
    LfParseError err;
} Lexer;

static int line_of(StrView s, size_t at) {
    int line = 1;
    for (size_t i = 0; i < at && i < s.len; i++)
        if (s.ptr[i] == '\n') line++;
    return line;
}

static StrView arena_view(Arena *a, const Str *s) {
    char *p = arena_strndup(a, s->ptr ? s->ptr : "", s->len);
    return sv_make(p, s->len);
}

static bool lex_fail(Lexer *lx, const char *msg, size_t at) {
    lx->err.message = sv_from_cstr(msg);
    lx->err.line = line_of(lx->s, at);
    return false;
}

static StrView sub(StrView s, size_t pos, size_t n) { return sv_make(s.ptr + pos, n); }

static bool read_number(Lexer *lx, LfToken *t) {
    const StrView s = lx->s;
    const size_t start = lx->pos;
    size_t p = lx->pos;
    if (s.ptr[p] == '0' && p + 1 < s.len && (s.ptr[p + 1] == 'x' || s.ptr[p + 1] == 'X')) {
        p += 2;
        bool dec = false;
        size_t digits = 0;
        while (p < s.len) {
            const char d = s.ptr[p];
            if (is_hex(d)) {
                p++;
                digits++;
            } else if (d == '.') {
                if (dec) return lex_fail(lx, "malformed number", start);
                dec = true;
                p++;
            } else if (d == 'p' || d == 'P') {
                if (digits == 0 && !dec) return lex_fail(lx, "malformed number", start);
                p++;
                if (p < s.len && (s.ptr[p] == '+' || s.ptr[p] == '-')) p++;
                if (p >= s.len || !is_digit(s.ptr[p])) return lex_fail(lx, "malformed number", start);
                while (p < s.len && is_digit(s.ptr[p])) p++;
                break;
            } else {
                break;
            }
        }
        if (p - start == 2) return lex_fail(lx, "malformed number", start);
    } else {
        bool dec = false;
        while (p < s.len) {
            const char d = s.ptr[p];
            if (is_digit(d)) {
                p++;
            } else if (d == '.') {
                if (dec) return lex_fail(lx, "malformed number", start);
                dec = true;
                p++;
            } else if (d == 'e' || d == 'E') {
                p++;
                if (p < s.len && (s.ptr[p] == '+' || s.ptr[p] == '-')) p++;
                if (p >= s.len || !is_digit(s.ptr[p])) return lex_fail(lx, "malformed number", start);
                while (p < s.len && is_digit(s.ptr[p])) p++;
                break;
            } else {
                break;
            }
        }
    }
    t->type = LF_TT_NUMBER;
    t->text = sub(s, start, p - start);
    lx->pos = p;
    return true;
}

static bool read_string(Lexer *lx, LfToken *t, char quote) {
    const StrView s = lx->s;
    const size_t start = lx->pos;
    size_t p = lx->pos + 1;
    bool escape = false, z = false;
    for (;;) {
        if (p >= s.len) return lex_fail(lx, "unfinished string", start);
        const char c = s.ptr[p];
        if (escape) {
            escape = false;
            z = true;
            p++;
            continue;
        }
        if (c == '\\') {
            escape = true;
            p++;
            continue;
        }
        if (c == '\n' || c == '\r') {
            if (!z) return lex_fail(lx, "unfinished string", start);
            z = false;
            p++;
            continue;
        }
        if (c == quote) break;
        p++;
    }
    t->type = LF_TT_STRING;
    t->quote = quote;
    t->text = sub(s, start + 1, p - start - 1);
    lx->pos = p + 1;
    return true;
}

// Reads a long bracket body starting at p (just after the opening `[`);
// on success *end is just past the closing bracket.
static bool read_long_body(Lexer *lx, size_t p, int blocks, StrView *body, size_t *end) {
    const StrView s = lx->s;
    const size_t n = (size_t)blocks + 2;
    for (size_t f = p; f + n <= s.len; f++) {
        if (s.ptr[f] != ']' || s.ptr[f + n - 1] != ']') continue;
        bool ok = true;
        for (size_t k = 1; k + 1 < n; k++)
            if (s.ptr[f + k] != '=') {
                ok = false;
                break;
            }
        if (!ok) continue;
        *body = sub(s, p, f - p);
        *end = f + n;
        return true;
    }
    return false;
}

static const char *const kSyms[] = {"...", "..", "==", "~=", "<=", ">=", "<<", ">>", "//", "::", "+",
                                    "-",   "*",  "/",  "%",  "^",  "#",  "&",  "~",  "|",  "<",  ">",
                                    "=",   "(",  ")",  "{",  "}",  "[",  "]",  ";",  ":",  ",",  "."};

// Lexes one token at pos; false on error (err set).
static bool lex_next(Lexer *lx, LfToken *t) {
    const StrView s = lx->s;
    const size_t start = lx->pos;
    memset(t, 0, sizeof *t);
    t->start = start;
    if (lx->pos >= s.len) {
        t->type = LF_TT_EOF;
        t->end = lx->pos;
        return true;
    }
    const char c = s.ptr[lx->pos];
    if (is_ident_start(c)) {
        size_t e = lx->pos + 1;
        while (e < s.len && (is_ident_start(s.ptr[e]) || is_digit(s.ptr[e]))) e++;
        t->text = sub(s, lx->pos, e - lx->pos);
        t->type = is_keyword(t->text) ? LF_TT_SYMBOL : LF_TT_IDENTIFIER;
        lx->pos = e;
    } else if (c == ' ' || c == '\t' || c == '\r') {
        size_t e = lx->pos + 1;
        while (e < s.len) {
            const char d = s.ptr[e];
            if (d == ' ' || d == '\t') {
                e++;
            } else if (d == '\n') {
                e++;
                break;
            } else if (d == '\r' && e + 1 < s.len && s.ptr[e + 1] == '\n') {
                e += 2;
                break;
            } else {
                break;
            }
        }
        t->type = LF_TT_WHITESPACE;
        t->text = sub(s, lx->pos, e - lx->pos);
        lx->pos = e;
    } else if (c == '\n') {
        t->type = LF_TT_WHITESPACE;
        t->text = SV_LIT("\n");
        lx->pos++;
    } else if (is_digit(c) || (c == '.' && lx->pos + 1 < s.len && is_digit(s.ptr[lx->pos + 1]))) {
        if (!read_number(lx, t)) return false;
    } else if (c == '"' || c == '\'') {
        if (!read_string(lx, t, c)) return false;
    } else if (c == '[' && lx->pos + 1 < s.len && (s.ptr[lx->pos + 1] == '[' || s.ptr[lx->pos + 1] == '=')) {
        size_t p = lx->pos + 1;
        int blocks = 0;
        while (p < s.len && s.ptr[p] == '=') {
            blocks++;
            p++;
        }
        if (p < s.len && s.ptr[p] == '[') {
            StrView body;
            if (!read_long_body(lx, p + 1, blocks, &body, &p)) return lex_fail(lx, "unfinished long string", start);
            t->type = LF_TT_STRING;
            t->quote = '[';
            t->blocks = blocks;
            t->text = body;
            lx->pos = p;
        } else {
            t->type = LF_TT_SYMBOL;
            t->text = SV_LIT("[");
            lx->pos++;
        }
    } else if (c == '-' && lx->pos + 1 < s.len && s.ptr[lx->pos + 1] == '-') {
        const size_t p = lx->pos + 2;
        if (p < s.len && s.ptr[p] == '[') {
            size_t q = p + 1;
            int blocks = 0;
            while (q < s.len && s.ptr[q] == '=') {
                blocks++;
                q++;
            }
            if (q < s.len && s.ptr[q] == '[') {
                StrView body;
                size_t endp = 0;
                if (!read_long_body(lx, q + 1, blocks, &body, &endp))
                    return lex_fail(lx, "unfinished long comment", start);
                t->type = LF_TT_MULTI_LINE_COMMENT;
                t->blocks = blocks;
                t->text = body;
                lx->pos = endp;
                t->end = lx->pos;
                return true;
            }
        }
        size_t e = p;
        while (e < s.len && s.ptr[e] != '\n') e++;
        t->type = LF_TT_SINGLE_LINE_COMMENT;
        t->text = sub(s, p, e - p);
        lx->pos = e;
    } else {
        bool found = false;
        for (size_t k = 0; k < sizeof kSyms / sizeof kSyms[0]; k++) {
            const StrView sv = sv_from_cstr(kSyms[k]);
            if (s.len - lx->pos >= sv.len && memcmp(s.ptr + lx->pos, sv.ptr, sv.len) == 0) {
                t->type = LF_TT_SYMBOL;
                t->text = sv;
                lx->pos += sv.len;
                found = true;
                break;
            }
        }
        if (!found) {
            Str msg = STR_INIT;
            str_append_cstr(&msg, "unexpected character '");
            str_push(&msg, c);
            str_push(&msg, '\'');
            lx->err.message = arena_view(lx->arena, &msg);
            str_free(&msg);
            lx->err.line = line_of(s, start);
            return false;
        }
    }
    t->end = lx->pos;
    return true;
}

static void *grow(Arena *a, void *items, size_t len, size_t *cap, size_t elem) {
    const size_t ncap = *cap ? *cap * 2 : 8;
    void *n = arena_alloc(a, xmul(ncap, elem));
    if (len) memcpy(n, items, len * elem);
    *cap = ncap;
    return n;
}

#define PUSH(a, items, len, cap, v)                                                    \
    do {                                                                               \
        if ((len) == (cap)) (items) = grow((a), (items), (len), &(cap), sizeof *(items)); \
        (items)[(len)++] = (v);                                                        \
    } while (0)

bool lf_lex(Arena *arena, StrView src, LfTokens *out, LfParseError *err) {
    Lexer lx;
    memset(&lx, 0, sizeof lx);
    lx.arena = arena;
    lx.s = src;
    LfToken *items = NULL;
    size_t len = 0, cap = 0;
    if (src.len >= 2 && src.ptr[0] == '#' && src.ptr[1] == '!') {
        size_t e = 0;
        while (e < src.len && src.ptr[e] != '\n') e++;
        LfToken sh;
        memset(&sh, 0, sizeof sh);
        sh.type = LF_TT_SHEBANG;
        sh.text = sub(src, 0, e);
        sh.start = 0;
        sh.end = e;
        PUSH(arena, items, len, cap, sh);
        lx.pos = e;
    }
    for (;;) {
        LfToken t;
        if (!lex_next(&lx, &t)) {
            *err = lx.err;
            out->items = items;
            out->len = len;
            return false;
        }
        const bool eof = t.type == LF_TT_EOF;
        PUSH(arena, items, len, cap, t);
        if (eof) {
            out->items = items;
            out->len = len;
            return true;
        }
    }
}

// ---- token references -------------------------------------------------------------

typedef struct Refs {
    LfTokenRef *items;
    size_t len, cap;
} Refs;

// Groups the raw token stream into TokenRefs with full-moon's trivia rules.
// The trivia arrays are slices of `toks`.
static Refs attach(Arena *a, LfTokens toks) {
    Refs refs = {NULL, 0, 0};
    size_t i = 0;
    while (i < toks.len) {
        LfTokenRef r;
        memset(&r, 0, sizeof r);
        const size_t lead0 = i;
        while (i < toks.len && lf_token_is_trivia(&toks.items[i])) i++;
        r.leading.items = toks.items + lead0;
        r.leading.len = i - lead0;
        if (i >= toks.len) break;
        r.tok = toks.items[i++];
        const bool eof = r.tok.type == LF_TT_EOF;
        if (!eof) {
            const size_t tr0 = i;
            while (i < toks.len && lf_token_is_trivia(&toks.items[i]) && toks.items[i].type != LF_TT_SHEBANG) {
                const bool nl =
                    toks.items[i].type == LF_TT_WHITESPACE && sv_find_char(toks.items[i].text, '\n', 0) != SV_NPOS;
                i++;
                if (nl) break;
            }
            r.trailing.items = toks.items + tr0;
            r.trailing.len = i - tr0;
        }
        if (r.leading.len == 0) r.leading.items = NULL;
        if (r.trailing.len == 0) r.trailing.items = NULL;
        PUSH(a, refs.items, refs.len, refs.cap, r);
        if (eof) break;
    }
    return refs;
}

static int bin_prec(const LfToken *t) {
    if (t->type != LF_TT_SYMBOL) return -1;
    const StrView s = t->text;
    if (sv_eq_cstr(s, "^")) return 12;
    if (sv_eq_cstr(s, "%") || sv_eq_cstr(s, "/") || sv_eq_cstr(s, "*") || sv_eq_cstr(s, "//")) return 10;
    if (sv_eq_cstr(s, "-") || sv_eq_cstr(s, "+")) return 9;
    if (sv_eq_cstr(s, "..")) return 8;
    if (sv_eq_cstr(s, "<<") || sv_eq_cstr(s, ">>")) return 7;
    if (sv_eq_cstr(s, "&")) return 6;
    if (sv_eq_cstr(s, "~")) return 5;
    if (sv_eq_cstr(s, "|")) return 4;
    if (sv_eq_cstr(s, ">") || sv_eq_cstr(s, ">=") || sv_eq_cstr(s, "<") || sv_eq_cstr(s, "<=") ||
        sv_eq_cstr(s, "~=") || sv_eq_cstr(s, "=="))
        return 3;
    if (sv_eq_cstr(s, "and")) return 2;
    if (sv_eq_cstr(s, "or")) return 1;
    return -1;
}

static bool is_right_assoc(const LfToken *t) {
    return t->type == LF_TT_SYMBOL && (sv_eq_cstr(t->text, "^") || sv_eq_cstr(t->text, ".."));
}

enum { kUnaryPrec = 11 };

// Deeper nesting than this (counting operator chains, whose trees are as
// deep as they are long) is refused rather than risking the stack: the
// formatter recurses through the tree several frames per level.
enum { kMaxDepth = 400 };

typedef struct Parser {
    Arena *a;
    LfTokenRef *r;
    size_t n;
    size_t i;
    StrView src;
    LfParseError err;
    int depth;
    jmp_buf fail;
} Parser;

static void *new_node(Parser *p, size_t size) { return arena_calloc(p->a, 1, size); }

static const LfTokenRef *cur(const Parser *p) { return &p->r[p->i]; }
static bool is(const Parser *p, const char *sym) { return lf_token_is_symbol(&p->r[p->i].tok, sym); }
static bool is_ident(const Parser *p) { return p->r[p->i].tok.type == LF_TT_IDENTIFIER; }
static bool peek_is(const Parser *p, const char *sym) {
    return p->i + 1 < p->n && lf_token_is_symbol(&p->r[p->i + 1].tok, sym);
}
static LfTokenRef take(Parser *p) { return p->r[p->i++]; }

#if defined(__GNUC__) || defined(__clang__)
__attribute__((noreturn))
#elif defined(_MSC_VER)
__declspec(noreturn)
#endif
static void parse_error(Parser *p, const char *msg_a, const char *msg_b) {
    Str m = STR_INIT;
    str_append_cstr(&m, msg_a);
    if (msg_b) {
        str_append_cstr(&m, msg_b);
        str_append_cstr(&m, "`");
    }
    str_append_cstr(&m, " near `");
    lf_append_token_text(&m, &cur(p)->tok);
    str_append_cstr(&m, "`");
    p->err.message = arena_view(p->a, &m);
    str_free(&m);
    int line = 1;
    const size_t at = cur(p)->tok.start;
    for (size_t k = 0; k < at && k < p->src.len; k++)
        if (p->src.ptr[k] == '\n') line++;
    p->err.line = line;
    longjmp(p->fail, 1);
}

static LfTokenRef expect(Parser *p, const char *sym) {
    if (!is(p, sym)) parse_error(p, "expected `", sym);
    return take(p);
}

static LfTokenRef expect_name(Parser *p) {
    if (!is_ident(p)) parse_error(p, "expected a name", NULL);
    return take(p);
}

static bool take_if(Parser *p, const char *sym, LfTokenRef *out) {
    if (is(p, sym)) {
        *out = take(p);
        return true;
    }
    return false;
}

static void depth_enter(Parser *p) {
    if (++p->depth > kMaxDepth) parse_error(p, "too deeply nested", NULL);
}
static void depth_leave(Parser *p) { p->depth--; }

static void list_push(Arena *a, LfList *l, const void *v, const LfTokenRef *punct) {
    LfPair pr;
    memset(&pr, 0, sizeof pr);
    pr.value = v;
    if (punct) {
        pr.has_punct = true;
        pr.punct = *punct;
    }
    PUSH(a, l->pairs, l->len, l->cap, pr);
}

static const LfTokenRef *ref_box(Parser *p, LfTokenRef t) {
    LfTokenRef *r = new_node(p, sizeof *r);
    *r = t;
    return r;
}

static void parse_block(Parser *p, LfBlock *b);
static const LfExpr *parse_expr(Parser *p);
static const LfExpr *parse_expr_prec(Parser *p, const LfExpr *lhs, int prec);
static const LfExpr *parse_primary(Parser *p);
static const LfFunctionBody *parse_func_body(Parser *p);
static LfFunctionCall *parse_prefix_suffixes(Parser *p);
static const LfTable *parse_table(Parser *p);

static bool starts_expr(const Parser *p) {
    const LfToken *t = &cur(p)->tok;
    if (t->type == LF_TT_NUMBER || t->type == LF_TT_STRING || t->type == LF_TT_IDENTIFIER) return true;
    if (t->type != LF_TT_SYMBOL) return false;
    const StrView s = t->text;
    return sv_eq_cstr(s, "function") || sv_eq_cstr(s, "true") || sv_eq_cstr(s, "false") || sv_eq_cstr(s, "nil") ||
           sv_eq_cstr(s, "...") || sv_eq_cstr(s, "(") || sv_eq_cstr(s, "{") || sv_eq_cstr(s, "-") ||
           sv_eq_cstr(s, "not") || sv_eq_cstr(s, "#") || sv_eq_cstr(s, "~");
}

static LfList parse_expr_list(Parser *p) {
    LfList l = {NULL, 0, 0};
    for (;;) {
        const LfExpr *e = parse_expr(p);
        if (is(p, ",")) {
            const LfTokenRef c = take(p);
            list_push(p->a, &l, e, &c);
        } else {
            list_push(p->a, &l, e, NULL);
            return l;
        }
    }
}

static const LfVar *to_var(Parser *p, const LfFunctionCall *pc) {
    LfVar *v = new_node(p, sizeof *v);
    if (pc->nsuffixes == 0) {
        if (!pc->prefix.is_name) parse_error(p, "cannot assign to a parenthesized expression", NULL);
        v->is_name = true;
        v->name = pc->prefix.name;
        return v;
    }
    if (lf_suffix_is_call(&pc->suffixes[pc->nsuffixes - 1])) parse_error(p, "cannot assign to a function call", NULL);
    v->is_name = false;
    v->expr = pc;
    return v;
}

// Parses a statement into *s; false when none starts here.
static bool parse_stmt(Parser *p, LfStmt *s) {
    if (is(p, "local")) {
        s->local_token = take(p);
        if (is(p, "function")) {
            s->kind = LF_SK_LOCAL_FUNCTION;
            s->function_token = take(p);
            s->name = expect_name(p);
            s->body = parse_func_body(p);
            return true;
        }
        s->kind = LF_SK_LOCAL;
        for (;;) {
            const LfTokenRef nm = expect_name(p);
            const LfAttribute *attr = NULL;
            if (is(p, "<")) {
                LfAttribute *at = new_node(p, sizeof *at);
                at->brackets.open = take(p);
                at->name = expect_name(p);
                at->brackets.close = expect(p, ">");
                attr = at;
            }
            PUSH(p->a, s->attributes, s->nattributes, s->attributes_cap, attr);
            if (is(p, ",")) {
                const LfTokenRef c = take(p);
                list_push(p->a, &s->names, ref_box(p, nm), &c);
            } else {
                list_push(p->a, &s->names, ref_box(p, nm), NULL);
                break;
            }
        }
        bool any = false;
        for (size_t k = 0; k < s->nattributes; k++) any = any || s->attributes[k] != NULL;
        if (!any) s->nattributes = 0;
        if (is(p, "=")) {
            s->has_equal = true;
            s->equal = take(p);
            s->exprs = parse_expr_list(p);
        }
        return true;
    }
    if (is(p, "do")) {
        s->kind = LF_SK_DO;
        s->first = take(p);
        LfBlock *b = new_node(p, sizeof *b);
        parse_block(p, b);
        s->block = b;
        s->end_token = expect(p, "end");
        return true;
    }
    if (is(p, "while")) {
        s->kind = LF_SK_WHILE;
        s->first = take(p);
        s->cond = parse_expr(p);
        s->do_token = expect(p, "do");
        LfBlock *b = new_node(p, sizeof *b);
        parse_block(p, b);
        s->block = b;
        s->end_token = expect(p, "end");
        return true;
    }
    if (is(p, "repeat")) {
        s->kind = LF_SK_REPEAT;
        s->first = take(p);
        LfBlock *b = new_node(p, sizeof *b);
        parse_block(p, b);
        s->block = b;
        s->end_token = expect(p, "until");
        s->cond = parse_expr(p);
        return true;
    }
    if (is(p, "if")) {
        s->kind = LF_SK_IF;
        s->first = take(p);
        s->cond = parse_expr(p);
        s->do_token = expect(p, "then");
        LfBlock *b = new_node(p, sizeof *b);
        parse_block(p, b);
        s->block = b;
        while (is(p, "elseif")) {
            LfElseIf ei;
            memset(&ei, 0, sizeof ei);
            ei.elseif_token = take(p);
            ei.cond = parse_expr(p);
            ei.then_token = expect(p, "then");
            parse_block(p, &ei.block);
            PUSH(p->a, s->elseifs, s->nelseifs, s->elseifs_cap, ei);
        }
        if (is(p, "else")) {
            s->has_else = true;
            s->else_token = take(p);
            LfBlock *eb = new_node(p, sizeof *eb);
            parse_block(p, eb);
            s->else_block = eb;
        }
        s->end_token = expect(p, "end");
        return true;
    }
    if (is(p, "for")) {
        s->first = take(p);
        LfTokenRef nm = expect_name(p);
        if (is(p, "=")) {
            s->kind = LF_SK_NUMERIC_FOR;
            s->index_var = nm;
            s->has_equal = true;
            s->equal = take(p);
            s->cond = parse_expr(p);
            s->comma1 = expect(p, ",");
            s->limit = parse_expr(p);
            if (is(p, ",")) {
                s->has_comma2 = true;
                s->comma2 = take(p);
                s->step = parse_expr(p);
            }
            s->do_token = expect(p, "do");
            LfBlock *b = new_node(p, sizeof *b);
            parse_block(p, b);
            s->block = b;
            s->end_token = expect(p, "end");
            return true;
        }
        s->kind = LF_SK_GENERIC_FOR;
        for (;;) {
            if (is(p, ",")) {
                const LfTokenRef c = take(p);
                list_push(p->a, &s->names, ref_box(p, nm), &c);
                nm = expect_name(p);
            } else {
                list_push(p->a, &s->names, ref_box(p, nm), NULL);
                break;
            }
        }
        s->in_token = expect(p, "in");
        s->exprs = parse_expr_list(p);
        s->do_token = expect(p, "do");
        LfBlock *b = new_node(p, sizeof *b);
        parse_block(p, b);
        s->block = b;
        s->end_token = expect(p, "end");
        return true;
    }
    if (is(p, "function")) {
        s->kind = LF_SK_FUNCTION_DECL;
        s->first = take(p);
        LfTokenRef nm = expect_name(p);
        for (;;) {
            if (is(p, ".")) {
                const LfTokenRef d = take(p);
                list_push(p->a, &s->fname.names, ref_box(p, nm), &d);
                nm = expect_name(p);
            } else {
                list_push(p->a, &s->fname.names, ref_box(p, nm), NULL);
                break;
            }
        }
        if (is(p, ":")) {
            const LfTokenRef c = take(p);
            const LfTokenRef m = expect_name(p);
            s->fname.has_method = true;
            s->fname.method_colon = c;
            s->fname.method_name = m;
        }
        s->body = parse_func_body(p);
        return true;
    }
    if (is(p, "goto") && p->i + 1 < p->n && p->r[p->i + 1].tok.type == LF_TT_IDENTIFIER) {
        s->kind = LF_SK_GOTO;
        s->first = take(p);
        s->name = expect_name(p);
        return true;
    }
    if (is(p, "::")) {
        s->kind = LF_SK_LABEL;
        s->first = take(p);
        s->name = expect_name(p);
        s->end_token = expect(p, "::");
        return true;
    }
    if (is_ident(p) || is(p, "(")) {
        const LfFunctionCall *pc = parse_prefix_suffixes(p);
        if (is(p, "=") || is(p, ",")) {
            s->kind = LF_SK_ASSIGNMENT;
            const LfVar *v = to_var(p, pc);
            for (;;) {
                if (is(p, ",")) {
                    const LfTokenRef c = take(p);
                    list_push(p->a, &s->vars, v, &c);
                    if (!(is_ident(p) || is(p, "("))) parse_error(p, "expected a variable", NULL);
                    v = to_var(p, parse_prefix_suffixes(p));
                } else {
                    list_push(p->a, &s->vars, v, NULL);
                    break;
                }
            }
            s->has_equal = true;
            s->equal = expect(p, "=");
            s->exprs = parse_expr_list(p);
            return true;
        }
        if (pc->nsuffixes == 0 || !lf_suffix_is_call(&pc->suffixes[pc->nsuffixes - 1]))
            parse_error(p, "expected a function call or assignment", NULL);
        s->kind = LF_SK_CALL;
        s->call = pc;
        return true;
    }
    return false;
}

static void parse_block(Parser *p, LfBlock *b) {
    depth_enter(p);
    memset(b, 0, sizeof *b);
    for (;;) {
        if (is(p, "return")) {
            LfLastPair *lp = new_node(p, sizeof *lp);
            lp->stmt.token = take(p);
            if (starts_expr(p)) lp->stmt.returns = parse_expr_list(p);
            lp->has_semi = take_if(p, ";", &lp->semi);
            b->last = lp;
            depth_leave(p);
            return;
        }
        if (is(p, "break")) {
            LfLastPair *lp = new_node(p, sizeof *lp);
            lp->stmt.is_break = true;
            lp->stmt.token = take(p);
            lp->has_semi = take_if(p, ";", &lp->semi);
            b->last = lp;
            depth_leave(p);
            return;
        }
        LfStmt *s = new_node(p, sizeof *s);
        if (!parse_stmt(p, s)) {
            depth_leave(p);
            return;
        }
        LfStmtSemi ss;
        memset(&ss, 0, sizeof ss);
        ss.stmt = s;
        ss.has_semi = take_if(p, ";", &ss.semi);
        PUSH(p->a, b->stmts, b->nstmts, b->cap, ss);
    }
}

static const LfFunctionBody *parse_func_body(Parser *p) {
    LfFunctionBody *b = new_node(p, sizeof *b);
    b->parens.open = expect(p, "(");
    if (!is(p, ")")) {
        for (;;) {
            if (is(p, "...")) {
                const LfTokenRef t = take(p);
                list_push(p->a, &b->params, ref_box(p, t), NULL);
                break;
            }
            const LfTokenRef t = expect_name(p);
            if (is(p, ",")) {
                const LfTokenRef c = take(p);
                list_push(p->a, &b->params, ref_box(p, t), &c);
            } else {
                list_push(p->a, &b->params, ref_box(p, t), NULL);
                break;
            }
        }
    }
    b->parens.close = expect(p, ")");
    parse_block(p, &b->block);
    b->end_token = expect(p, "end");
    return b;
}

static bool parse_args(Parser *p, LfFunctionArgs *a) {
    if (is(p, "(")) {
        a->kind = LF_ARGS_PARENS;
        a->parens.open = take(p);
        LfList args = {NULL, 0, 0};
        if (!is(p, ")")) args = parse_expr_list(p);
        a->args = args;
        a->parens.close = expect(p, ")");
        return true;
    }
    if (is(p, "{")) {
        a->kind = LF_ARGS_TABLE;
        a->table = parse_table(p);
        return true;
    }
    if (cur(p)->tok.type == LF_TT_STRING) {
        a->kind = LF_ARGS_STRING;
        a->str = take(p);
        return true;
    }
    return false;
}

static LfFunctionCall *parse_prefix_suffixes(Parser *p) {
    LfFunctionCall *c = new_node(p, sizeof *c);
    size_t cap = 0;
    if (is(p, "(")) {
        LfExpr *pe = new_node(p, sizeof *pe);
        pe->kind = LF_EK_PAREN;
        pe->contained.open = take(p);
        pe->rhs = parse_expr(p);
        pe->contained.close = expect(p, ")");
        c->prefix.is_name = false;
        c->prefix.expr = pe;
    } else {
        c->prefix.is_name = true;
        c->prefix.name = expect_name(p);
    }
    for (;;) {
        LfSuffix s;
        memset(&s, 0, sizeof s);
        if (is(p, ".")) {
            s.kind = LF_SUFFIX_INDEX;
            s.index.is_dot = true;
            s.index.dot = take(p);
            s.index.name = expect_name(p);
        } else if (is(p, "[")) {
            s.kind = LF_SUFFIX_INDEX;
            s.index.is_dot = false;
            s.index.brackets.open = take(p);
            s.index.expr = parse_expr(p);
            s.index.brackets.close = expect(p, "]");
        } else if (is(p, ":")) {
            s.kind = LF_SUFFIX_METHOD;
            s.colon = take(p);
            s.method_name = expect_name(p);
            if (!parse_args(p, &s.args)) parse_error(p, "expected function arguments", NULL);
        } else if (is(p, "(") || is(p, "{") || cur(p)->tok.type == LF_TT_STRING) {
            s.kind = LF_SUFFIX_ANON;
            parse_args(p, &s.args);
        } else {
            break;
        }
        PUSH(p->a, c->suffixes, c->nsuffixes, cap, s);
    }
    return c;
}

static const LfTable *parse_table(Parser *p) {
    LfTable *t = new_node(p, sizeof *t);
    t->braces.open = expect(p, "{");
    while (!is(p, "}")) {
        LfField *f = new_node(p, sizeof *f);
        if (is(p, "[")) {
            f->kind = LF_FIELD_EXPR_KEY;
            f->brackets.open = take(p);
            f->key = parse_expr(p);
            f->brackets.close = expect(p, "]");
            f->equal = expect(p, "=");
            f->value = parse_expr(p);
        } else if (is_ident(p) && peek_is(p, "=")) {
            f->kind = LF_FIELD_NAME_KEY;
            f->name = take(p);
            f->equal = take(p);
            f->value = parse_expr(p);
        } else {
            f->kind = LF_FIELD_NO_KEY;
            f->value = parse_expr(p);
        }
        if (is(p, ",") || is(p, ";")) {
            const LfTokenRef sep = take(p);
            list_push(p->a, &t->fields, f, &sep);
        } else {
            list_push(p->a, &t->fields, f, NULL);
            break;
        }
    }
    t->braces.close = expect(p, "}");
    return t;
}

static const LfExpr *parse_primary(Parser *p) {
    depth_enter(p);
    const LfToken *t = &cur(p)->tok;
    LfExpr *e = new_node(p, sizeof *e);
    if (t->type == LF_TT_NUMBER) {
        e->kind = LF_EK_NUMBER;
        e->tok = take(p);
        depth_leave(p);
        return e;
    }
    if (t->type == LF_TT_STRING) {
        e->kind = LF_EK_STRING;
        e->tok = take(p);
        depth_leave(p);
        return e;
    }
    if (t->type == LF_TT_SYMBOL) {
        const StrView s = t->text;
        if (sv_eq_cstr(s, "function")) {
            LfAnonFn *f = new_node(p, sizeof *f);
            f->function_token = take(p);
            f->body = parse_func_body(p);
            e->kind = LF_EK_FUNCTION;
            e->func = f;
            depth_leave(p);
            return e;
        }
        if (sv_eq_cstr(s, "true") || sv_eq_cstr(s, "false") || sv_eq_cstr(s, "nil") || sv_eq_cstr(s, "...")) {
            e->kind = LF_EK_SYMBOL;
            e->tok = take(p);
            depth_leave(p);
            return e;
        }
        if (sv_eq_cstr(s, "{")) {
            e->kind = LF_EK_TABLE;
            e->table = parse_table(p);
            depth_leave(p);
            return e;
        }
        if (sv_eq_cstr(s, "-") || sv_eq_cstr(s, "not") || sv_eq_cstr(s, "#") || sv_eq_cstr(s, "~")) {
            e->kind = LF_EK_UNARY;
            e->tok = take(p);
            const LfExpr *operand = parse_primary(p);
            e->rhs = parse_expr_prec(p, operand, kUnaryPrec);
            depth_leave(p);
            return e;
        }
    }
    if (t->type == LF_TT_IDENTIFIER || lf_token_is_symbol(t, "(")) {
        LfFunctionCall *c = parse_prefix_suffixes(p);
        if (c->nsuffixes == 0) {
            if (c->prefix.is_name) {
                e->kind = LF_EK_VAR;
                LfVar *v = new_node(p, sizeof *v);
                v->is_name = true;
                v->name = c->prefix.name;
                e->var = v;
                depth_leave(p);
                return e;
            }
            depth_leave(p);
            return c->prefix.expr;
        }
        if (lf_suffix_is_call(&c->suffixes[c->nsuffixes - 1])) {
            e->kind = LF_EK_CALL;
            e->call = c;
            depth_leave(p);
            return e;
        }
        e->kind = LF_EK_VAR;
        LfVar *v = new_node(p, sizeof *v);
        v->is_name = false;
        v->expr = c;
        e->var = v;
        depth_leave(p);
        return e;
    }
    parse_error(p, "expected an expression", NULL);
    return NULL;
}

static const LfExpr *parse_expr_prec(Parser *p, const LfExpr *lhs, int prec) {
    depth_enter(p);
    int chain = 0;
    for (;;) {
        if (p->depth + chain > kMaxDepth) parse_error(p, "too deeply nested", NULL);
        const int pr = bin_prec(&cur(p)->tok);
        if (pr < 0 || pr < prec) {
            depth_leave(p);
            return lhs;
        }
        const LfTokenRef op = take(p);
        const LfExpr *rhs = parse_primary(p);
        for (;;) {
            const int np = bin_prec(&cur(p)->tok);
            if (np < 0) break;
            int search = 0;
            if (np > pr) {
                search = pr + 1;
            } else if (is_right_assoc(&cur(p)->tok) && np == pr) {
                search = pr;
            } else {
                break;
            }
            rhs = parse_expr_prec(p, rhs, search);
        }
        LfExpr *b = new_node(p, sizeof *b);
        b->kind = LF_EK_BINARY;
        b->lhs = lhs;
        b->tok = op;
        b->rhs = rhs;
        lhs = b;
        chain++;
    }
}

static const LfExpr *parse_expr(Parser *p) { return parse_expr_prec(p, parse_primary(p), 0); }

static bool run_parser(Parser *p, LfAst *out) {
    if (setjmp(p->fail)) return false;
    parse_block(p, &out->block);
    if (cur(p)->tok.type != LF_TT_EOF) parse_error(p, "unexpected token", NULL);
    out->eof = *cur(p);
    return true;
}

bool lf_parse(Arena *arena, StrView src, LfAst *out, LfParseError *err) {
    LfTokens toks;
    memset(out, 0, sizeof *out);
    if (!lf_lex(arena, src, &toks, err)) return false;
    Parser *p = arena_calloc(arena, 1, sizeof *p);
    const Refs refs = attach(arena, toks);
    p->a = arena;
    p->r = refs.items;
    p->n = refs.len;
    p->src = src;
    if (!run_parser(p, out)) {
        *err = p->err;
        return false;
    }
    return true;
}

// ---- walks ----------------------------------------------------------------------

typedef struct W {
    LfTokFn f;
    void *ud;
    bool node;
} W;

#define F(t) (w->f(w->ud, (t)))

static bool walk_expr(W *w, const LfExpr *e);
static bool walk_block(W *w, const LfBlock *b);
static bool walk_table(W *w, const LfTable *t);
static bool walk_call(W *w, const LfFunctionCall *c);
static bool walk_body(W *w, const LfFunctionBody *b);
static bool walk_var(W *w, const LfVar *v);
static bool walk_field(W *w, const LfField *f);

static bool walk_elem(W *w, LfNodeKind k, const void *v) {
    switch (k) {
    case LF_N_TOKREF:
        return F((const LfTokenRef *)v);
    case LF_N_EXPR:
        return walk_expr(w, v);
    case LF_N_VAR:
        return walk_var(w, v);
    case LF_N_FIELD:
        return walk_field(w, v);
    default:
        abort();
    }
    return false;
}

static bool walk_list(W *w, const LfList *l, LfNodeKind elem) {
    for (size_t i = 0; i < l->len; i++) {
        if (walk_elem(w, elem, l->pairs[i].value)) return true;
        if (l->pairs[i].has_punct && F(&l->pairs[i].punct)) return true;
    }
    return false;
}

static bool walk_span(W *w, const LfSpan *c) { return F(&c->open) || F(&c->close); }

static bool walk_prefix(W *w, const LfPrefix *p) { return p->is_name ? F(&p->name) : walk_expr(w, p->expr); }

static bool walk_args(W *w, const LfFunctionArgs *a) {
    switch (a->kind) {
    case LF_ARGS_PARENS:
        if (w->node) return F(&a->parens.open) || F(&a->parens.close) || walk_list(w, &a->args, LF_N_EXPR);
        return F(&a->parens.open) || walk_list(w, &a->args, LF_N_EXPR) || F(&a->parens.close);
    case LF_ARGS_STRING:
        return F(&a->str);
    case LF_ARGS_TABLE:
        return walk_table(w, a->table);
    }
    return false;
}

static bool walk_index(W *w, const LfIndex *i) {
    if (i->is_dot) return F(&i->dot) || F(&i->name);
    if (w->node) return F(&i->brackets.open) || F(&i->brackets.close) || walk_expr(w, i->expr);
    return F(&i->brackets.open) || walk_expr(w, i->expr) || F(&i->brackets.close);
}

static bool walk_suffix(W *w, const LfSuffix *s) {
    switch (s->kind) {
    case LF_SUFFIX_ANON:
        return walk_args(w, &s->args);
    case LF_SUFFIX_METHOD:
        return F(&s->colon) || F(&s->method_name) || walk_args(w, &s->args);
    case LF_SUFFIX_INDEX:
        return walk_index(w, &s->index);
    }
    return false;
}

static bool walk_call(W *w, const LfFunctionCall *c) {
    if (walk_prefix(w, &c->prefix)) return true;
    for (size_t i = 0; i < c->nsuffixes; i++)
        if (walk_suffix(w, &c->suffixes[i])) return true;
    return false;
}

static bool walk_var(W *w, const LfVar *v) { return v->is_name ? F(&v->name) : walk_call(w, v->expr); }

static bool walk_field(W *w, const LfField *fd) {
    switch (fd->kind) {
    case LF_FIELD_EXPR_KEY:
        if (w->node)
            return F(&fd->brackets.open) || F(&fd->brackets.close) || walk_expr(w, fd->key) || F(&fd->equal) ||
                   walk_expr(w, fd->value);
        return F(&fd->brackets.open) || walk_expr(w, fd->key) || F(&fd->brackets.close) || F(&fd->equal) ||
               walk_expr(w, fd->value);
    case LF_FIELD_NAME_KEY:
        return F(&fd->name) || F(&fd->equal) || walk_expr(w, fd->value);
    case LF_FIELD_NO_KEY:
        return walk_expr(w, fd->value);
    }
    return false;
}

static bool walk_table(W *w, const LfTable *t) {
    if (w->node) return F(&t->braces.open) || F(&t->braces.close) || walk_list(w, &t->fields, LF_N_FIELD);
    return F(&t->braces.open) || walk_list(w, &t->fields, LF_N_FIELD) || F(&t->braces.close);
}

static bool walk_body(W *w, const LfFunctionBody *b) {
    if (w->node)
        return F(&b->parens.open) || F(&b->parens.close) || walk_list(w, &b->params, LF_N_TOKREF) ||
               walk_block(w, &b->block) || F(&b->end_token);
    return F(&b->parens.open) || walk_list(w, &b->params, LF_N_TOKREF) || F(&b->parens.close) ||
           walk_block(w, &b->block) || F(&b->end_token);
}

static bool walk_expr(W *w, const LfExpr *e) {
    switch (e->kind) {
    case LF_EK_BINARY:
        return walk_expr(w, e->lhs) || F(&e->tok) || walk_expr(w, e->rhs);
    case LF_EK_PAREN:
        if (w->node) return F(&e->contained.open) || F(&e->contained.close) || walk_expr(w, e->rhs);
        return F(&e->contained.open) || walk_expr(w, e->rhs) || F(&e->contained.close);
    case LF_EK_UNARY:
        return F(&e->tok) || walk_expr(w, e->rhs);
    case LF_EK_FUNCTION:
        return F(&e->func->function_token) || walk_body(w, e->func->body);
    case LF_EK_CALL:
        return walk_call(w, e->call);
    case LF_EK_TABLE:
        return walk_table(w, e->table);
    case LF_EK_NUMBER:
    case LF_EK_STRING:
    case LF_EK_SYMBOL:
        return F(&e->tok);
    case LF_EK_VAR:
        return walk_var(w, e->var);
    }
    return false;
}

static bool walk_attr(W *w, const LfAttribute *a) {
    if (w->node) return F(&a->brackets.open) || F(&a->brackets.close) || F(&a->name);
    return F(&a->brackets.open) || F(&a->name) || F(&a->brackets.close);
}

static bool walk_fname(W *w, const LfFunctionName *n) {
    if (walk_list(w, &n->names, LF_N_TOKREF)) return true;
    if (n->has_method) return F(&n->method_colon) || F(&n->method_name);
    return false;
}

static bool walk_last(W *w, const LfLastStmt *s) { return F(&s->token) || walk_list(w, &s->returns, LF_N_EXPR); }

static bool walk_stmt(W *w, const LfStmt *s) {
    switch (s->kind) {
    case LF_SK_ASSIGNMENT:
        return walk_list(w, &s->vars, LF_N_VAR) || F(&s->equal) || walk_list(w, &s->exprs, LF_N_EXPR);
    case LF_SK_LOCAL: {
        if (F(&s->local_token)) return true;
        if (w->node) {
            if (walk_list(w, &s->names, LF_N_TOKREF)) return true;
            for (size_t k = 0; k < s->nattributes; k++)
                if (s->attributes[k] && walk_attr(w, s->attributes[k])) return true;
        } else {
            for (size_t i = 0; i < s->names.len; i++) {
                if (F((const LfTokenRef *)s->names.pairs[i].value)) return true;
                if (i < s->nattributes && s->attributes[i] && walk_attr(w, s->attributes[i])) return true;
                if (s->names.pairs[i].has_punct && F(&s->names.pairs[i].punct)) return true;
            }
        }
        if (s->has_equal && F(&s->equal)) return true;
        return walk_list(w, &s->exprs, LF_N_EXPR);
    }
    case LF_SK_CALL:
        return walk_call(w, s->call);
    case LF_SK_DO:
        return F(&s->first) || walk_block(w, s->block) || F(&s->end_token);
    case LF_SK_WHILE:
        return F(&s->first) || walk_expr(w, s->cond) || F(&s->do_token) || walk_block(w, s->block) ||
               F(&s->end_token);
    case LF_SK_REPEAT:
        return F(&s->first) || walk_block(w, s->block) || F(&s->end_token) || walk_expr(w, s->cond);
    case LF_SK_IF: {
        if (F(&s->first) || walk_expr(w, s->cond) || F(&s->do_token) || walk_block(w, s->block)) return true;
        for (size_t k = 0; k < s->nelseifs; k++) {
            const LfElseIf *ei = &s->elseifs[k];
            if (F(&ei->elseif_token) || walk_expr(w, ei->cond) || F(&ei->then_token) || walk_block(w, &ei->block))
                return true;
        }
        if (s->has_else && (F(&s->else_token) || walk_block(w, s->else_block))) return true;
        return F(&s->end_token);
    }
    case LF_SK_NUMERIC_FOR:
        if (F(&s->first) || F(&s->index_var) || F(&s->equal) || walk_expr(w, s->cond) || F(&s->comma1) ||
            walk_expr(w, s->limit))
            return true;
        if (s->has_comma2 && (F(&s->comma2) || walk_expr(w, s->step))) return true;
        return F(&s->do_token) || walk_block(w, s->block) || F(&s->end_token);
    case LF_SK_GENERIC_FOR:
        return F(&s->first) || walk_list(w, &s->names, LF_N_TOKREF) || F(&s->in_token) ||
               walk_list(w, &s->exprs, LF_N_EXPR) || F(&s->do_token) || walk_block(w, s->block) || F(&s->end_token);
    case LF_SK_FUNCTION_DECL:
        return F(&s->first) || walk_fname(w, &s->fname) || walk_body(w, s->body);
    case LF_SK_LOCAL_FUNCTION:
        return F(&s->local_token) || F(&s->function_token) || F(&s->name) || walk_body(w, s->body);
    case LF_SK_GOTO:
        return F(&s->first) || F(&s->name);
    case LF_SK_LABEL:
        return F(&s->first) || F(&s->name) || F(&s->end_token);
    }
    return false;
}

static bool walk_block(W *w, const LfBlock *b) {
    for (size_t i = 0; i < b->nstmts; i++) {
        if (walk_stmt(w, b->stmts[i].stmt)) return true;
        if (b->stmts[i].has_semi && F(&b->stmts[i].semi)) return true;
    }
    if (b->last) {
        if (walk_last(w, &b->last->stmt)) return true;
        if (b->last->has_semi && F(&b->last->semi)) return true;
    }
    return false;
}

#undef F

LfNodeKind lf_list_elem_kind(LfNodeKind list_kind) {
    switch (list_kind) {
    case LF_N_LIST_EXPR:
        return LF_N_EXPR;
    case LF_N_LIST_VAR:
        return LF_N_VAR;
    case LF_N_LIST_TOKREF:
        return LF_N_TOKREF;
    case LF_N_LIST_FIELD:
        return LF_N_FIELD;
    default:
        abort();
    }
    return LF_N_TOKREF;
}

bool lf_walk(LfNodeKind kind, const void *node, LfTokFn f, void *ud, bool node_order) {
    W w = {f, ud, node_order};
    switch (kind) {
    case LF_N_TOKREF:
        return f(ud, node);
    case LF_N_EXPR:
        return walk_expr(&w, node);
    case LF_N_VAR:
        return walk_var(&w, node);
    case LF_N_PREFIX:
        return walk_prefix(&w, node);
    case LF_N_SUFFIX:
        return walk_suffix(&w, node);
    case LF_N_ARGS:
        return walk_args(&w, node);
    case LF_N_INDEX:
        return walk_index(&w, node);
    case LF_N_CALL:
        return walk_call(&w, node);
    case LF_N_FIELD:
        return walk_field(&w, node);
    case LF_N_TABLE:
        return walk_table(&w, node);
    case LF_N_BODY:
        return walk_body(&w, node);
    case LF_N_ATTR:
        return walk_attr(&w, node);
    case LF_N_FNAME:
        return walk_fname(&w, node);
    case LF_N_STMT:
        return walk_stmt(&w, node);
    case LF_N_LAST:
        return walk_last(&w, node);
    case LF_N_BLOCK:
        return walk_block(&w, node);
    case LF_N_SPAN:
        return walk_span(&w, node);
    case LF_N_LIST_EXPR:
    case LF_N_LIST_VAR:
    case LF_N_LIST_TOKREF:
    case LF_N_LIST_FIELD:
        return walk_list(&w, node, lf_list_elem_kind(kind));
    }
    return false;
}

// ---- printing -----------------------------------------------------------------

static bool print_tok(void *ud, const LfTokenRef *t) {
    Str *out = ud;
    for (size_t i = 0; i < t->leading.len; i++) lf_append_token_text(out, &t->leading.items[i]);
    lf_append_token_text(out, &t->tok);
    for (size_t i = 0; i < t->trailing.len; i++) lf_append_token_text(out, &t->trailing.items[i]);
    return false;
}

void lf_print(Str *out, LfNodeKind kind, const void *node) { lf_walk(kind, node, print_tok, out, false); }

void lf_print_ast(Str *out, const LfAst *ast) {
    lf_print(out, LF_N_BLOCK, &ast->block);
    lf_print(out, LF_N_TOKREF, &ast->eof);
}

// ---- first / last tokens ------------------------------------------------------------
//
// One walk serves both the read-only lookups (arena NULL: nothing is
// copied, the node is only read) and the writable ones (every child on the
// path is copied into the arena and re-linked into its now-private parent).

static void *clone(Arena *a, const void *p, size_t size) {
    void *q = arena_alloc(a, size);
    memcpy(q, p, size);
    return q;
}

// The child behind `field`, made private when copying.
#define OWN(a, field) ((a) ? (void *)((field) = clone((a), (field), sizeof *(field))) : (void *)(field))
#define OWN_ARR(a, arr, n) ((a) ? (void *)((arr) = clone((a), (arr), sizeof *(arr) * (n))) : (void *)(arr))

size_t lf_node_size(LfNodeKind kind) {
    switch (kind) {
    case LF_N_TOKREF:
        return sizeof(LfTokenRef);
    case LF_N_EXPR:
        return sizeof(LfExpr);
    case LF_N_VAR:
        return sizeof(LfVar);
    case LF_N_PREFIX:
        return sizeof(LfPrefix);
    case LF_N_SUFFIX:
        return sizeof(LfSuffix);
    case LF_N_ARGS:
        return sizeof(LfFunctionArgs);
    case LF_N_INDEX:
        return sizeof(LfIndex);
    case LF_N_CALL:
        return sizeof(LfFunctionCall);
    case LF_N_FIELD:
        return sizeof(LfField);
    case LF_N_TABLE:
        return sizeof(LfTable);
    case LF_N_BODY:
        return sizeof(LfFunctionBody);
    case LF_N_ATTR:
        return sizeof(LfAttribute);
    case LF_N_FNAME:
        return sizeof(LfFunctionName);
    case LF_N_STMT:
        return sizeof(LfStmt);
    case LF_N_LAST:
        return sizeof(LfLastStmt);
    case LF_N_BLOCK:
        return sizeof(LfBlock);
    case LF_N_SPAN:
        return sizeof(LfSpan);
    case LF_N_LIST_EXPR:
    case LF_N_LIST_VAR:
    case LF_N_LIST_TOKREF:
    case LF_N_LIST_FIELD:
        return sizeof(LfList);
    }
    return 0;
}

static LfTokenRef *tok_path(Arena *a, LfNodeKind kind, void *node, bool last);

static LfTokenRef *list_path(Arena *a, LfList *l, LfNodeKind elem, bool last) {
    if (l->len == 0) return NULL;
    LfPair *pairs = OWN_ARR(a, l->pairs, l->len);
    if (a) l->cap = l->len;
    LfPair *pr = &pairs[last ? l->len - 1 : 0];
    void *v = a ? (void *)(pr->value = clone(a, pr->value, lf_node_size(elem))) : (void *)pr->value;
    return tok_path(a, elem, v, last);
}

static LfTokenRef *expr_path(Arena *a, LfExpr *e, bool last) {
    switch (e->kind) {
    case LF_EK_BINARY:
        if (!last) return expr_path(a, OWN(a, e->lhs), false);
        return expr_path(a, OWN(a, e->rhs), true);
    case LF_EK_UNARY:
        if (!last) return &e->tok;
        return expr_path(a, OWN(a, e->rhs), true);
    case LF_EK_PAREN:
        return last ? &e->contained.close : &e->contained.open;
    case LF_EK_NUMBER:
    case LF_EK_STRING:
    case LF_EK_SYMBOL:
        return &e->tok;
    case LF_EK_FUNCTION: {
        LfAnonFn *f = OWN(a, e->func);
        if (!last) return &f->function_token;
        LfFunctionBody *b = OWN(a, f->body);
        return &b->end_token;
    }
    case LF_EK_CALL:
        return tok_path(a, LF_N_CALL, OWN(a, e->call), last);
    case LF_EK_TABLE: {
        LfTable *t = OWN(a, e->table);
        return last ? &t->braces.close : &t->braces.open;
    }
    case LF_EK_VAR:
        return tok_path(a, LF_N_VAR, OWN(a, e->var), last);
    }
    return NULL;
}

static LfTokenRef *args_path(Arena *a, LfFunctionArgs *x, bool last) {
    switch (x->kind) {
    case LF_ARGS_PARENS:
        return last ? &x->parens.close : &x->parens.open;
    case LF_ARGS_STRING:
        return &x->str;
    case LF_ARGS_TABLE: {
        LfTable *t = OWN(a, x->table);
        return last ? &t->braces.close : &t->braces.open;
    }
    }
    return NULL;
}

static LfTokenRef *suffix_path(Arena *a, LfSuffix *s, bool last) {
    switch (s->kind) {
    case LF_SUFFIX_ANON:
        return args_path(a, &s->args, last);
    case LF_SUFFIX_METHOD:
        return last ? args_path(a, &s->args, true) : &s->colon;
    case LF_SUFFIX_INDEX:
        if (s->index.is_dot) return last ? &s->index.name : &s->index.dot;
        return last ? &s->index.brackets.close : &s->index.brackets.open;
    }
    return NULL;
}

static LfTokenRef *prefix_path(Arena *a, LfPrefix *p, bool last) {
    return p->is_name ? &p->name : expr_path(a, OWN(a, p->expr), last);
}

static LfTokenRef *call_path(Arena *a, LfFunctionCall *c, bool last) {
    if (!last || c->nsuffixes == 0) return prefix_path(a, &c->prefix, last);
    LfSuffix *sfx = OWN_ARR(a, c->suffixes, c->nsuffixes);
    return suffix_path(a, &sfx[c->nsuffixes - 1], true);
}

static LfTokenRef *stmt_path(Arena *a, LfStmt *s, bool last) {
    if (!last) {
        switch (s->kind) {
        case LF_SK_ASSIGNMENT:
            return list_path(a, &s->vars, LF_N_VAR, false);
        case LF_SK_LOCAL:
        case LF_SK_LOCAL_FUNCTION:
            return &s->local_token;
        case LF_SK_CALL:
            return call_path(a, OWN(a, s->call), false);
        default:
            return &s->first;
        }
    }
    switch (s->kind) {
    case LF_SK_ASSIGNMENT:
        return list_path(a, &s->exprs, LF_N_EXPR, true);
    case LF_SK_LOCAL:
        if (s->exprs.len) return list_path(a, &s->exprs, LF_N_EXPR, true);
        if (s->nattributes && s->attributes[s->nattributes - 1]) {
            const LfAttribute **attrs = OWN_ARR(a, s->attributes, s->nattributes);
            LfAttribute *at = OWN(a, attrs[s->nattributes - 1]);
            return &at->brackets.close;
        }
        return list_path(a, &s->names, LF_N_TOKREF, true);
    case LF_SK_CALL:
        return call_path(a, OWN(a, s->call), true);
    case LF_SK_REPEAT:
        return expr_path(a, OWN(a, s->cond), true);
    case LF_SK_FUNCTION_DECL:
    case LF_SK_LOCAL_FUNCTION: {
        LfFunctionBody *b = OWN(a, s->body);
        return &b->end_token;
    }
    case LF_SK_GOTO:
        return &s->name;
    default:
        return &s->end_token;
    }
}

static LfTokenRef *tok_path(Arena *a, LfNodeKind kind, void *node, bool last) {
    switch (kind) {
    case LF_N_TOKREF:
        return node;
    case LF_N_EXPR:
        return expr_path(a, node, last);
    case LF_N_VAR: {
        LfVar *v = node;
        return v->is_name ? &v->name : call_path(a, OWN(a, v->expr), last);
    }
    case LF_N_PREFIX:
        return prefix_path(a, node, last);
    case LF_N_SUFFIX:
        return suffix_path(a, node, last);
    case LF_N_ARGS:
        return args_path(a, node, last);
    case LF_N_CALL:
        return call_path(a, node, last);
    case LF_N_FIELD: {
        LfField *f = node;
        if (last) return expr_path(a, OWN(a, f->value), true);
        switch (f->kind) {
        case LF_FIELD_EXPR_KEY:
            return &f->brackets.open;
        case LF_FIELD_NAME_KEY:
            return &f->name;
        case LF_FIELD_NO_KEY:
            return expr_path(a, OWN(a, f->value), false);
        }
        return NULL;
    }
    case LF_N_TABLE: {
        LfTable *t = node;
        return last ? &t->braces.close : &t->braces.open;
    }
    case LF_N_BODY: {
        LfFunctionBody *b = node;
        return last ? &b->end_token : &b->parens.open;
    }
    case LF_N_ATTR: {
        LfAttribute *at = node;
        return last ? &at->brackets.close : &at->brackets.open;
    }
    case LF_N_FNAME: {
        LfFunctionName *n = node;
        if (last && n->has_method) return &n->method_name;
        return list_path(a, &n->names, LF_N_TOKREF, last);
    }
    case LF_N_STMT:
        return stmt_path(a, node, last);
    case LF_N_LAST: {
        LfLastStmt *s = node;
        if (!last || s->returns.len == 0) return &s->token;
        return list_path(a, &s->returns, LF_N_EXPR, true);
    }
    case LF_N_SPAN: {
        LfSpan *c = node;
        return last ? &c->close : &c->open;
    }
    case LF_N_LIST_EXPR:
    case LF_N_LIST_VAR:
    case LF_N_LIST_TOKREF:
    case LF_N_LIST_FIELD:
        return list_path(a, node, lf_list_elem_kind(kind), last);
    case LF_N_INDEX:
    case LF_N_BLOCK:
        break;
    }
    abort();
    return NULL;
}

const LfTokenRef *lf_first_tok(LfNodeKind kind, const void *node) { return tok_path(NULL, kind, (void *)node, false); }
const LfTokenRef *lf_last_tok(LfNodeKind kind, const void *node) { return tok_path(NULL, kind, (void *)node, true); }
LfTokenRef *lf_first_tok_mut(Arena *arena, LfNodeKind kind, void *node) { return tok_path(arena, kind, node, false); }
LfTokenRef *lf_last_tok_mut(Arena *arena, LfNodeKind kind, void *node) { return tok_path(arena, kind, node, true); }
