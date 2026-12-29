// mep's Lua formatter: a C port of the layout rules of StyLua 2.3.1
// (https://github.com/JohnnyMorganz/StyLua, MPL-2.0) -- its behaviour, not
// its text: the same shapes, hanging decisions, comment placement and
// blank-line rules, re-expressed over mep's own CST (lua_format_cst.h), so
// that with StyLua's default configuration the output matches `stylua -`
// byte for byte. This file holds the token/trivia layer (StyLua's
// general.rs, trivia_util.rs), blocks, statements and assignments;
// lua_format_expr.c holds expressions, calls, functions and tables.
#include "lua_format.h"

#include <setjmp.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "lua_format_internal.h"

struct LfState {
    Arena arena;
    size_t work_left;
    jmp_buf exhausted;
    Str scratch;
};

Arena *lf_arena(const LfCtx *ctx) { return &ctx->st->arena; }

void lf_spend_work(const LfCtx *ctx) {
    if (ctx->st->work_left == 0) longjmp(ctx->st->exhausted, 1);
    ctx->st->work_left--;
}

LfLines lf_lines(StrView s) {
    LfLines r = {0, 0, 0};
    size_t i = 0;
    while (i < s.len) {
        const size_t e = sv_find_char(s, '\n', i);
        size_t len;
        if (e == SV_NPOS) {
            len = s.len - i;
            i = s.len;
        } else {
            len = e - i;
            if (len > 0 && s.ptr[e - 1] == '\r') len--;
            i = e + 1;
        }
        if (r.count == 0) r.first_len = len;
        r.last_len = len;
        r.count++;
        if (e == SV_NPOS) break;
    }
    return r;
}

// ---- shapes ---------------------------------------------------------------------

LfShape shape_new(const LfCtx *ctx) {
    LfShape s;
    memset(&s, 0, sizeof s);
    s.indent.width = ctx->cfg.indent_width;
    s.column_width = ctx->cfg.column_width;
    return s;
}
LfShape shape_infinite(LfShape s) {
    s.column_width = SIZE_MAX;
    return s;
}
LfShape shape_with_indent(LfShape s, LfIndent i) {
    s.indent = i;
    return s;
}
LfShape shape_inc_block(LfShape s) {
    s.indent.block++;
    return s;
}
LfShape shape_inc_additional(LfShape s) {
    s.indent.additional++;
    return s;
}
LfShape shape_add_indent_level(LfShape s, size_t n) {
    s.indent.additional += n;
    return s;
}
LfShape shape_with_additional(LfShape s, size_t n) {
    s.indent.additional = n;
    return s;
}
size_t shape_used(LfShape s) { return (s.indent.block + s.indent.additional) * s.indent.width + s.offset; }
bool shape_over(LfShape s) { return shape_used(s) > s.column_width; }
LfShape shape_add(LfShape s, size_t w) {
    s.offset += w;
    return s;
}
LfShape shape_simple(LfShape s) {
    s.simple_heuristics = true;
    return s;
}
LfShape shape_reset(LfShape s) {
    s.offset = 0;
    return s;
}
LfShape shape_take_first(LfShape s, LfLines l) { return shape_add(s, l.count == 0 ? 0 : l.first_len); }
LfShape shape_take_last(LfShape s, LfLines l) {
    if (l.count == 0) return shape_add(s, 0);
    if (l.count > 1) return shape_add(shape_reset(s), l.last_len);
    return shape_add(s, l.last_len);
}

// ---- printing ---------------------------------------------------------------------

typedef struct PrintCtx {
    Str *out;  // NULL: only count
    size_t len;
    const LfTokenRef *skip_lead;
    const LfTokenRef *skip_trail;
} PrintCtx;

static bool print_cb(void *ud, const LfTokenRef *t) {
    PrintCtx *p = ud;
    if (t != p->skip_lead)
        for (size_t i = 0; i < t->leading.len; i++) {
            if (p->out) lf_append_token_text(p->out, &t->leading.items[i]);
            p->len += lf_token_text_len(&t->leading.items[i]);
        }
    if (p->out) lf_append_token_text(p->out, &t->tok);
    p->len += lf_token_text_len(&t->tok);
    if (t != p->skip_trail)
        for (size_t i = 0; i < t->trailing.len; i++) {
            if (p->out) lf_append_token_text(p->out, &t->trailing.items[i]);
            p->len += lf_token_text_len(&t->trailing.items[i]);
        }
    return false;
}

static void print_ex(PrintCtx *p, LfNodeKind kind, const void *node, bool strip_lead, bool strip_trail) {
    p->len = 0;
    p->skip_lead = strip_lead ? lf_first_tok(kind, node) : NULL;
    p->skip_trail = strip_trail ? lf_last_tok(kind, node) : NULL;
    lf_walk(kind, node, print_cb, p, false);
}

size_t lf_len(LfNodeKind kind, const void *node, bool strip_lead, bool strip_trail) {
    PrintCtx p;
    p.out = NULL;
    print_ex(&p, kind, node, strip_lead, strip_trail);
    return p.len;
}

StrView lf_scratch_print(const LfCtx *ctx, LfNodeKind kind, const void *node, bool strip_lead, bool strip_trail) {
    PrintCtx p;
    p.out = &ctx->st->scratch;
    str_clear(p.out);
    print_ex(&p, kind, node, strip_lead, strip_trail);
    return str_view(p.out);
}

LfLines lf_node_lines(const LfCtx *ctx, LfNodeKind kind, const void *node, bool strip_lead, bool strip_trail) {
    return lf_lines(lf_scratch_print(ctx, kind, node, strip_lead, strip_trail));
}

// ---- token arrays -----------------------------------------------------------------

const LfTokens kNoToks = {NULL, 0};

void *lf_new(const LfCtx *ctx, size_t size) { return arena_calloc(lf_arena(ctx), 1, size); }

void *lf_clone(const LfCtx *ctx, LfNodeKind kind, const void *node) {
    const size_t size = lf_node_size(kind);
    void *p = arena_alloc(lf_arena(ctx), size);
    memcpy(p, node, size);
    return p;
}

void tb_push(const LfCtx *ctx, LfTokBuf *b, LfToken t) {
    if (b->len == b->cap) {
        const size_t ncap = b->cap ? b->cap * 2 : 4;
        LfToken *n = arena_alloc(lf_arena(ctx), xmul(ncap, sizeof *n));
        if (b->len) memcpy(n, b->items, b->len * sizeof *n);
        b->items = n;
        b->cap = ncap;
    }
    b->items[b->len++] = t;
}

void tb_append(const LfCtx *ctx, LfTokBuf *b, LfTokens v) {
    for (size_t i = 0; i < v.len; i++) tb_push(ctx, b, v.items[i]);
}

LfTokens tb_done(LfTokBuf *b) {
    LfTokens r = {b->items, b->len};
    return r;
}

void toks_append(const LfCtx *ctx, LfTokens *v, LfTokens more) {
    if (more.len == 0) return;
    LfToken *n = arena_alloc(lf_arena(ctx), xmul(v->len + more.len, sizeof *n));
    if (v->len) memcpy(n, v->items, v->len * sizeof *n);
    memcpy(n + v->len, more.items, more.len * sizeof *n);
    v->items = n;
    v->len += more.len;
}

void toks_push(const LfCtx *ctx, LfTokens *v, LfToken t) {
    LfTokens one = {&t, 1};
    toks_append(ctx, v, one);
}

LfTokens toks1(const LfCtx *ctx, LfToken t) {
    LfToken *n = arena_alloc(lf_arena(ctx), sizeof *n);
    *n = t;
    LfTokens r = {n, 1};
    return r;
}

LfTokens toks2(const LfCtx *ctx, LfToken a, LfToken b) {
    LfToken *n = arena_alloc(lf_arena(ctx), 2 * sizeof *n);
    n[0] = a;
    n[1] = b;
    LfTokens r = {n, 2};
    return r;
}

void list_push(const LfCtx *ctx, LfList *l, const void *v, const LfTokenRef *punct) {
    if (l->len == l->cap) {
        const size_t ncap = l->cap ? l->cap * 2 : 4;
        LfPair *n = arena_alloc(lf_arena(ctx), xmul(ncap, sizeof *n));
        if (l->len) memcpy(n, l->pairs, l->len * sizeof *n);
        l->pairs = n;
        l->cap = ncap;
    }
    LfPair *pr = &l->pairs[l->len++];
    memset(pr, 0, sizeof *pr);
    pr->value = v;
    if (punct) {
        pr->has_punct = true;
        pr->punct = *punct;
    }
}

static void list_push_pair(const LfCtx *ctx, LfList *l, const LfPair *pr) {
    list_push(ctx, l, pr->value, pr->has_punct ? &pr->punct : NULL);
}

// ---- trivia updates -------------------------------------------------------------

LfFT ft_append(LfTokens t) {
    LfFT f = {LF_FT_APPEND, t};
    return f;
}
LfFT ft_replace(LfTokens t) {
    LfFT f = {LF_FT_REPLACE, t};
    return f;
}
LfFT ft_no_change(void) {
    LfFT f = {LF_FT_NO_CHANGE, {NULL, 0}};
    return f;
}

void apply_ft(const LfCtx *ctx, LfTokens *dst, LfFT ft) {
    if (ft.mode == LF_FT_APPEND) {
        toks_append(ctx, dst, ft.v);
    } else if (ft.mode == LF_FT_REPLACE) {
        *dst = ft.v;
    }
}

const void *upd_trivia(const LfCtx *ctx, LfNodeKind kind, const void *n, LfFT lead, LfFT trail) {
    if (lead.mode == LF_FT_NO_CHANGE && trail.mode == LF_FT_NO_CHANGE) return n;
    void *c = lf_clone(ctx, kind, n);
    if (lead.mode != LF_FT_NO_CHANGE) {
        LfTokenRef *t = lf_first_tok_mut(lf_arena(ctx), kind, c);
        if (t) apply_ft(ctx, &t->leading, lead);
    }
    if (trail.mode != LF_FT_NO_CHANGE) {
        LfTokenRef *t = lf_last_tok_mut(lf_arena(ctx), kind, c);
        if (t) apply_ft(ctx, &t->trailing, trail);
    }
    return c;
}

const void *upd_lead(const LfCtx *ctx, LfNodeKind kind, const void *n, LfFT ft) {
    return upd_trivia(ctx, kind, n, ft, ft_no_change());
}

const void *upd_trail(const LfCtx *ctx, LfNodeKind kind, const void *n, LfFT ft) {
    return upd_trivia(ctx, kind, n, ft_no_change(), ft);
}

LfTokens lead_trivia(LfNodeKind kind, const void *n) {
    const LfTokenRef *t = lf_first_tok(kind, n);
    return t ? t->leading : kNoToks;
}

LfTokens trail_trivia(LfNodeKind kind, const void *n) {
    const LfTokenRef *t = lf_last_tok(kind, n);
    return t ? t->trailing : kNoToks;
}

bool is_comment_search(const LfToken *t, LfCS s) {
    switch (s) {
    case LF_CS_SINGLE:
        return t->type == LF_TT_SINGLE_LINE_COMMENT;
    case LF_CS_MULTILINE:
        return t->type == LF_TT_MULTI_LINE_COMMENT;
    case LF_CS_ALL:
        return lf_token_is_comment(t);
    }
    return false;
}

bool any_comment(LfTokens v, LfCS s) {
    for (size_t i = 0; i < v.len; i++)
        if (is_comment_search(&v.items[i], s)) return true;
    return false;
}

bool trivia_is_newline(const LfToken *t) {
    return t->type == LF_TT_WHITESPACE && sv_find_char(t->text, '\n', 0) != SV_NPOS;
}

bool trivia_is_whitespace(const LfToken *t) { return t->type == LF_TT_WHITESPACE; }

bool has_leading_comments(LfNodeKind kind, const void *n, LfCS s) { return any_comment(lead_trivia(kind, n), s); }
bool has_trailing_comments(LfNodeKind kind, const void *n, LfCS s) { return any_comment(trail_trivia(kind, n), s); }

LfTokens leading_comments(const LfCtx *ctx, LfNodeKind kind, const void *n) {
    LfTokBuf b = {NULL, 0, 0};
    const LfTokens lead = lead_trivia(kind, n);
    for (size_t i = 0; i < lead.len; i++)
        if (lf_token_is_comment(&lead.items[i])) tb_push(ctx, &b, lead.items[i]);
    return tb_done(&b);
}

LfTokens trailing_comments_search(const LfCtx *ctx, LfNodeKind kind, const void *n, LfCS s) {
    LfTokBuf b = {NULL, 0, 0};
    const LfTokens trail = trail_trivia(kind, n);
    for (size_t i = 0; i < trail.len; i++)
        if (is_comment_search(&trail.items[i], s)) {
            tb_push(ctx, &b, lf_spaces(ctx, 1));
            tb_push(ctx, &b, trail.items[i]);
        }
    return tb_done(&b);
}

LfTokens trailing_comments(const LfCtx *ctx, LfNodeKind kind, const void *n) {
    return trailing_comments_search(ctx, kind, n, LF_CS_ALL);
}

const void *take_leading_comments(const LfCtx *ctx, LfNodeKind kind, const void *n, LfTokens *comments) {
    *comments = leading_comments(ctx, kind, n);
    return upd_lead(ctx, kind, n, ft_replace(kNoToks));
}

const void *take_trailing_comments(const LfCtx *ctx, LfNodeKind kind, const void *n, LfTokens *comments) {
    *comments = trailing_comments(ctx, kind, n);
    return upd_trail(ctx, kind, n, ft_replace(kNoToks));
}

const void *take_trailing_trivia(const LfCtx *ctx, LfNodeKind kind, const void *n, LfTokens *trivia) {
    *trivia = trail_trivia(kind, n);
    return upd_trail(ctx, kind, n, ft_replace(kNoToks));
}

bool token_contains_comments(const LfTokenRef *t) {
    return any_comment(t->leading, LF_CS_ALL) || any_comment(t->trailing, LF_CS_ALL);
}

static bool contains_comments_cb(void *ud, const LfTokenRef *t) {
    (void)ud;
    return token_contains_comments(t);
}

bool contains_comments(LfNodeKind kind, const void *n) { return lf_walk(kind, n, contains_comments_cb, NULL, true); }

bool has_inline_comments(LfNodeKind kind, const void *n) {
    switch (kind) {
    case LF_N_TOKREF:
    case LF_N_VAR:
        return false;
    case LF_N_EXPR:
        return expr_has_inline_comments(n);
    default:
        abort();
    }
    return false;
}

bool punctuated_inline_comments(const LfCtx *ctx, const LfList *p, LfNodeKind elem, bool include_leading) {
    (void)ctx;
    for (size_t i = 0; i < p->len; i++) {
        const LfPair *pr = &p->pairs[i];
        if (i + 1 < p->len && has_trailing_comments(elem, pr->value, LF_CS_ALL)) return true;
        if ((pr->has_punct && token_contains_comments(&pr->punct)) ||
            (include_leading && has_leading_comments(elem, pr->value, LF_CS_ALL)) || has_inline_comments(elem, pr->value))
            return true;
    }
    return false;
}

bool spans_multiple_lines(const LfCtx *ctx, LfNodeKind kind, const void *n) {
    return lf_node_lines(ctx, kind, n, false, false).count > 1;
}

LfRange lf_range(LfNodeKind kind, const void *n) {
    const LfTokenRef *a = lf_first_tok(kind, n);
    const LfTokenRef *b = lf_last_tok(kind, n);
    LfRange r = {a ? a->tok.start : 0, b ? b->tok.end : 0};
    return r;
}

static bool over_budget_cb(void *ud, const LfTokenRef *t) {
    Str *s = ud;
    for (size_t i = 0; i < t->leading.len; i++)
        if (!lf_token_is_comment(&t->leading.items[i])) lf_append_token_text(s, &t->leading.items[i]);
    lf_append_token_text(s, &t->tok);
    for (size_t i = 0; i < t->trailing.len; i++)
        if (!lf_token_is_comment(&t->trailing.items[i])) lf_append_token_text(s, &t->trailing.items[i]);
    return false;
}

bool test_over_budget(const LfCtx *ctx, LfShape shape, LfNodeKind kind, const void *n) {
    Str *s = &ctx->st->scratch;
    str_clear(s);
    lf_walk(kind, n, over_budget_cb, s, true);
    const StrView v = str_view(s);
    size_t i = 0, line = 0;
    while (i < v.len) {
        const size_t e = sv_find_char(v, '\n', i);
        size_t len;
        if (e == SV_NPOS) {
            len = v.len - i;
        } else {
            len = e - i;
            if (len > 0 && v.ptr[e - 1] == '\r') len--;
        }
        const LfShape sh = line == 0 ? shape : shape_reset(shape);
        if (shape_over(shape_add(sh, len))) return true;
        line++;
        if (e == SV_NPOS) break;
        i = e + 1;
    }
    return false;
}

// ---- tokens the formatter makes ----------------------------------------------------

enum { kRunCache = 256 };
static const char kSpaceRun[kRunCache + 1] =
    "                                                                                                                                "
    "                                                                                                                                ";
static const char kTabRun[kRunCache + 1] =
    "\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t"
    "\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t"
    "\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t"
    "\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t";

static LfToken run_token(const LfCtx *ctx, const char *run, char c, size_t n) {
    LfToken t;
    memset(&t, 0, sizeof t);
    t.type = LF_TT_WHITESPACE;
    if (n <= kRunCache) {
        t.text = sv_make(run, n);
    } else {
        char *p = arena_alloc(lf_arena(ctx), n);
        memset(p, c, n);
        t.text = sv_make(p, n);
    }
    return t;
}

LfToken lf_spaces(const LfCtx *ctx, size_t n) { return run_token(ctx, kSpaceRun, ' ', n); }
LfToken lf_tabs(const LfCtx *ctx, size_t n) { return run_token(ctx, kTabRun, '\t', n); }

LfToken newline_tok(void) {
    LfToken t;
    memset(&t, 0, sizeof t);
    t.type = LF_TT_WHITESPACE;
    t.text = SV_LIT("\n");
    return t;
}

LfToken indent_trivia(const LfCtx *ctx, LfShape shape) {
    const size_t level = shape.indent.block + shape.indent.additional;
    return ctx->cfg.tabs ? lf_tabs(ctx, level) : lf_spaces(ctx, level * ctx->cfg.indent_width);
}

LfTokenRef lf_sym(const LfCtx *ctx, const char *text) {
    LfTokenRef r;
    memset(&r, 0, sizeof r);
    const size_t n = strlen(text);
    size_t a = 0;
    while (a < n && text[a] == ' ') a++;
    size_t b = n;
    while (b > a && text[b - 1] == ' ') b--;
    if (a > 0) r.leading = toks1(ctx, lf_spaces(ctx, a));
    r.tok.type = LF_TT_SYMBOL;
    r.tok.text = sv_make(text + a, b - a);
    r.tok.start = a;
    r.tok.end = b;
    if (b < n) r.trailing = toks1(ctx, lf_spaces(ctx, n - b));
    return r;
}

// ---- general.rs -------------------------------------------------------------------

static char quote_to_use(StrView lit) {
    size_t singles = 0, doubles = 0;
    for (size_t i = 0; i < lit.len; i++) {
        if (lit.ptr[i] == '\'') singles++;
        if (lit.ptr[i] == '"') doubles++;
    }
    if (singles == 0 && doubles == 0) return '"';
    if (singles == doubles) return '"';
    return singles > doubles ? '"' : '\'';
}

static size_t utf8_len(unsigned char c) {
    if (c < 0x80) return 1;
    if ((c >> 5) == 0x6) return 2;
    if ((c >> 4) == 0xE) return 3;
    if ((c >> 3) == 0x1E) return 4;
    return 1;
}

static bool necessary_escape(StrView ch) {
    if (ch.len != 1) return false;  // any multi-byte character is unnecessary to escape
    const char c = ch.ptr[0];
    // UNNECESSARY_ESCAPES = ^[^\n\r"'0-9\\abfnrtuvxz]$
    if (c == '\n' || c == '\r' || c == '"' || c == '\'' || c == '\\') return true;
    if (c >= '0' && c <= '9') return true;
    return c != '\0' && strchr("abfnrtuvxz", c) != NULL;
}

static StrView arena_copy(const LfCtx *ctx, const Str *s) {
    char *p = arena_alloc(lf_arena(ctx), s->len + 1);
    if (s->len) memcpy(p, s->ptr, s->len);
    p[s->len] = '\0';
    return sv_make(p, s->len);
}

static StrView format_string_literal(const LfCtx *ctx, StrView lit, char quote) {
    Str out = STR_INIT;
    str_reserve(&out, lit.len);
    size_t i = 0;
    while (i < lit.len) {
        const char c = lit.ptr[i];
        if (c == '\\' && i + 1 < lit.len && (lit.ptr[i + 1] == '"' || lit.ptr[i + 1] == '\'')) {
            const char q = lit.ptr[i + 1];
            if (q == quote) str_push(&out, '\\');
            str_push(&out, q);
            i += 2;
        } else if (c == '"' || c == '\'') {
            if (c == quote) str_push(&out, '\\');
            str_push(&out, c);
            i++;
        } else if (c == '\\' && i + 1 < lit.len) {
            size_t n = utf8_len((unsigned char)lit.ptr[i + 1]);
            if (n > lit.len - i - 1) n = lit.len - i - 1;
            const StrView ch = sv_make(lit.ptr + i + 1, n);
            if (necessary_escape(ch)) str_push(&out, '\\');
            str_append(&out, ch);
            i += 1 + n;
        } else {
            str_push(&out, c);
            i++;
        }
    }
    const StrView r = arena_copy(ctx, &out);
    str_free(&out);
    return r;
}

static StrView trim_end(StrView s) {
    size_t e = s.len;
    while (e > 0 && (s.ptr[e - 1] == ' ' || s.ptr[e - 1] == '\t' || s.ptr[e - 1] == '\r' || s.ptr[e - 1] == '\n' ||
                     s.ptr[e - 1] == '\f' || s.ptr[e - 1] == '\v'))
        e--;
    return sv_make(s.ptr, e);
}

static StrView normalize_newlines(const LfCtx *ctx, StrView s) {
    if (sv_find(s, SV_LIT("\r\n"), 0) == SV_NPOS) return s;
    char *p = arena_alloc(lf_arena(ctx), s.len + 1);
    size_t n = 0;
    for (size_t i = 0; i < s.len; i++) {
        if (s.ptr[i] == '\r' && i + 1 < s.len && s.ptr[i + 1] == '\n') continue;
        p[n++] = s.ptr[i];
    }
    p[n] = '\0';
    return sv_make(p, n);
}

LfFormattedToken format_token(const LfCtx *ctx, const LfToken *t, LfFTT type, LfShape shape) {
    LfFormattedToken r;
    memset(&r, 0, sizeof r);
    r.tok.type = t->type;
    r.tok.blocks = t->blocks;
    r.tok.quote = t->quote;
    switch (t->type) {
    case LF_TT_NUMBER:
        if (t->text.len && t->text.ptr[0] == '.') {
            char *p = arena_alloc(lf_arena(ctx), t->text.len + 2);
            p[0] = '0';
            memcpy(p + 1, t->text.ptr, t->text.len);
            p[t->text.len + 1] = '\0';
            r.tok.text = sv_make(p, t->text.len + 1);
        } else {
            r.tok.text = t->text;
        }
        break;
    case LF_TT_STRING:
        if (t->quote == '[') {
            r.tok.text = normalize_newlines(ctx, t->text);
        } else {
            const char q = quote_to_use(t->text);
            r.tok.text = format_string_literal(ctx, t->text, q);
            r.tok.quote = q;
        }
        break;
    case LF_TT_SHEBANG:
        r.tok.text = trim_end(t->text);
        r.has_trailing = true;
        r.trailing = toks1(ctx, newline_tok());
        break;
    case LF_TT_SINGLE_LINE_COMMENT:
        r.tok.text = trim_end(t->text);
        if (type == LF_FTT_LEADING) {
            r.has_leading = r.has_trailing = true;
            r.leading = toks1(ctx, indent_trivia(ctx, shape));
            r.trailing = toks1(ctx, newline_tok());
        } else if (type == LF_FTT_TRAILING) {
            r.has_leading = true;
            r.leading = toks1(ctx, lf_spaces(ctx, 1));
        }
        break;
    case LF_TT_MULTI_LINE_COMMENT:
        if (type == LF_FTT_LEADING) {
            r.has_leading = r.has_trailing = true;
            r.leading = toks1(ctx, indent_trivia(ctx, shape));
            r.trailing = toks1(ctx, newline_tok());
        }
        r.tok.text = normalize_newlines(ctx, t->text);
        break;
    default:
        r.tok.text = t->text;
        break;
    }
    return r;
}

LfTokens trivia_to_vec(const LfCtx *ctx, const LfFormattedToken *ft) {
    LfTokBuf b = {NULL, 0, 0};
    tb_append(ctx, &b, ft->leading);
    tb_push(ctx, &b, ft->tok);
    tb_append(ctx, &b, ft->trailing);
    return tb_done(&b);
}

LfTokens load_token_trivia(const LfCtx *ctx, LfTokens trivia, LfFTT type, LfShape shape) {
    if (trivia.len == 0) return kNoToks;
    // Each trivia token becomes at most three (indent, the token, a newline).
    LfTokBuf out = {arena_alloc(lf_arena(ctx), xmul(3 * trivia.len, sizeof(LfToken))), 0, 3 * trivia.len};
    int newlines = 0;
    for (size_t i = 0; i < trivia.len; i++) {
        const LfToken *t = &trivia.items[i];
        if (t->type == LF_TT_WHITESPACE) {
            if (type == LF_FTT_LEADING) {
                if (sv_find_char(t->text, '\n', 0) != SV_NPOS) {
                    newlines++;
                    if (newlines == 1) tb_push(ctx, &out, newline_tok());
                }
            } else if (type == LF_FTT_TRAILING) {
                if (i + 1 < trivia.len && trivia.items[i + 1].type == LF_TT_MULTI_LINE_COMMENT &&
                    sv_find_char(t->text, '\n', 0) == SV_NPOS)
                    tb_push(ctx, &out, lf_spaces(ctx, 1));
            }
            continue;
        }
        if (t->type == LF_TT_SHEBANG || lf_token_is_comment(t)) {
            if (type == LF_FTT_LEADING && i + 1 < trivia.len && trivia.items[i + 1].type == LF_TT_WHITESPACE &&
                sv_find_char(trivia.items[i + 1].text, '\n', 0) != SV_NPOS)
                i++;
            newlines = 0;
        } else {
            newlines = 0;
        }
        const LfFormattedToken ft = format_token(ctx, t, type, shape);
        tb_append(ctx, &out, ft.leading);
        tb_push(ctx, &out, ft.tok);
        tb_append(ctx, &out, ft.trailing);
    }
    return tb_done(&out);
}

LfTokenRef format_token_ref(const LfCtx *ctx, const LfTokenRef *t, LfShape shape) {
    LfTokenRef r;
    memset(&r, 0, sizeof r);
    r.leading = load_token_trivia(ctx, t->leading, LF_FTT_LEADING, shape);
    r.trailing = load_token_trivia(ctx, t->trailing, LF_FTT_TRAILING, shape);
    r.tok = format_token(ctx, &t->tok, LF_FTT_TOKEN, shape).tok;
    return r;
}

LfTokenRef format_symbol(const LfCtx *ctx, const LfTokenRef *cur, const LfTokenRef *wanted, LfShape shape) {
    LfTokenRef r;
    memset(&r, 0, sizeof r);
    r.leading = load_token_trivia(ctx, cur->leading, LF_FTT_LEADING, shape);
    const LfTokens trail = load_token_trivia(ctx, cur->trailing, LF_FTT_TRAILING, shape);
    toks_append(ctx, &r.leading, wanted->leading);
    r.trailing = wanted->trailing;
    toks_append(ctx, &r.trailing, trail);
    r.tok = wanted->tok;
    return r;
}

LfTokenRef fmt_symbol(const LfCtx *ctx, const LfTokenRef *cur, const char *text, LfShape shape) {
    const LfTokenRef wanted = lf_sym(ctx, text);
    return format_symbol(ctx, cur, &wanted, shape);
}

LfTokenRef format_end_token(const LfCtx *ctx, const LfTokenRef *t, LfEndTokenType type, LfShape shape) {
    const LfTokens lead = load_token_trivia(ctx, t->leading, LF_FTT_LEADING,
                                            type == LF_END_INDENT_COMMENTS ? shape_inc_additional(shape) : shape);
    const LfTokens trail = load_token_trivia(ctx, t->trailing, LF_FTT_TRAILING, shape);
    // Drop the newlines at the end of the block (walking backwards), until a comment is seen.
    LfToken *kept = lead.len ? arena_alloc(lf_arena(ctx), lead.len * sizeof *kept) : NULL;
    size_t nkept = 0;
    bool stop = false;
    for (size_t k = lead.len; k-- > 0;) {
        const LfToken *x = &lead.items[k];
        if (x->type == LF_TT_WHITESPACE) {
            const bool next_is_comment = k > 0 && lf_token_is_comment(&lead.items[k - 1]);
            if (!stop && sv_find_char(x->text, '\n', 0) != SV_NPOS && !next_is_comment) continue;
            kept[nkept++] = *x;
        } else {
            kept[nkept++] = *x;
            stop = true;
        }
    }
    for (size_t a = 0, b = nkept; a + 1 < b; a++, b--) {
        const LfToken tmp = kept[a];
        kept[a] = kept[b - 1];
        kept[b - 1] = tmp;
    }
    LfTokenRef r;
    memset(&r, 0, sizeof r);
    r.leading.items = nkept ? kept : NULL;
    r.leading.len = nkept;
    r.tok = t->tok;
    r.tok.start = r.tok.end = 0;
    r.trailing = trail;
    return r;
}

LfSpan format_contained_span(const LfCtx *ctx, const LfSpan *c, LfShape shape) {
    LfSpan r;
    r.open = format_token_ref(ctx, &c->open, shape);
    r.close = format_token_ref(ctx, &c->close, shape);
    return r;
}

LfTokenRef format_eof(const LfCtx *ctx, const LfTokenRef *eof, LfShape shape) {
    if (should_format_node_skip(ctx, eof->leading)) return *eof;
    LfTokens lead = load_token_trivia(ctx, eof->leading, LF_FTT_LEADING, shape);
    bool only_ws = true;
    for (size_t i = 0; i < lead.len; i++) only_ws = only_ws && lead.items[i].type == LF_TT_WHITESPACE;
    LfTokenRef r;
    memset(&r, 0, sizeof r);
    r.tok.type = LF_TT_EOF;
    if (only_ws) return r;
    while (lead.len && lead.items[lead.len - 1].type == LF_TT_WHITESPACE) lead.len--;
    toks_push(ctx, &lead, newline_tok());
    r.leading = lead;
    return r;
}

LfTokens prepend_newline_indent_trivia(const LfCtx *ctx, LfTokens leading, LfShape shape) {
    LfTokBuf out = {NULL, 0, 0};
    for (size_t i = 0; i < leading.len; i++)
        if (lf_token_is_comment(&leading.items[i])) {
            tb_push(ctx, &out, newline_tok());
            tb_push(ctx, &out, indent_trivia(ctx, shape));
            tb_push(ctx, &out, leading.items[i]);
        }
    tb_push(ctx, &out, newline_tok());
    tb_push(ctx, &out, indent_trivia(ctx, shape));
    return tb_done(&out);
}

const void *prepend_newline_indent(const LfCtx *ctx, LfNodeKind kind, const void *n, LfShape shape) {
    return upd_lead(ctx, kind, n, ft_replace(prepend_newline_indent_trivia(ctx, lead_trivia(kind, n), shape)));
}

LfTokenRef prepend_newline_indent_tok(const LfCtx *ctx, const LfTokenRef *t, LfShape shape) {
    return *(const LfTokenRef *)prepend_newline_indent(ctx, LF_N_TOKREF, t, shape);
}

// ---- punctuated lists ----------------------------------------------------------------

LfList format_punctuated(const LfCtx *ctx, const LfList *old, LfNodeKind elem, LfShape shape, LfFmtFn fmt) {
    LfList list = {NULL, 0, 0};
    for (size_t i = 0; i < old->len; i++) {
        const LfPair *pr = &old->pairs[i];
        if (pr->has_punct) {
            const void *v = fmt(ctx, pr->value, shape);
            LfTokenRef p = fmt_symbol(ctx, &pr->punct, ",", shape);
            toks_push(ctx, &p.trailing, lf_spaces(ctx, 1));
            shape = shape_add(shape_take_last(shape, lf_node_lines(ctx, elem, v, false, false)), 2);
            list_push(ctx, &list, v, &p);
        } else {
            list_push(ctx, &list, fmt(ctx, pr->value, shape), NULL);
        }
    }
    return list;
}

LfList format_punctuated_multiline(const LfCtx *ctx, const LfList *old, LfNodeKind elem, LfShape shape, LfFmtFn fmt,
                                   size_t hang_level) {
    LfList out = {NULL, 0, 0};
    const LfShape hanging =
        hang_level != LF_NO_HANG ? shape_with_indent(shape, shape_add_indent_level(shape, hang_level).indent) : shape;
    for (size_t idx = 0; idx < old->len; idx++) {
        const LfPair *pr = &old->pairs[idx];
        const LfShape sh = idx == 0 ? shape : shape_reset(hanging);
        const void *v = fmt(ctx, pr->value, sh);
        if (idx != 0) v = prepend_newline_indent(ctx, elem, v, hanging);
        if (pr->has_punct) {
            LfTokens tc = trailing_comments(ctx, elem, v);
            v = upd_trail(ctx, elem, v, ft_replace(kNoToks));
            LfTokenRef p = fmt_symbol(ctx, &pr->punct, ",", sh);
            toks_append(ctx, &tc, p.trailing);
            p.trailing = tc;
            list_push(ctx, &out, v, &p);
        } else {
            list_push(ctx, &out, v, NULL);
        }
    }
    return out;
}

LfList try_format_punctuated(const LfCtx *ctx, const LfList *old, LfNodeKind elem, LfShape shape, LfFmtFn fmt,
                             size_t hang_level) {
    if (punctuated_inline_comments(ctx, old, elem, false))
        return format_punctuated_multiline(ctx, old, elem, shape, fmt, hang_level);
    return format_punctuated(ctx, old, elem, shape, fmt);
}

void format_contained_punctuated_multiline(const LfCtx *ctx, const LfSpan *parens, const LfList *args,
                                           LfNodeKind elem, LfFmtFn fmt, LfShape shape, LfSpan *out_parens,
                                           LfList *out_list) {
    LfTokenRef open = format_token_ref(ctx, &parens->open, shape);
    toks_push(ctx, &open.trailing, newline_tok());
    LfTokenRef close = format_end_token(ctx, &parens->close, LF_END_INDENT_COMMENTS, shape);
    toks_push(ctx, &close.leading, indent_trivia(ctx, shape));
    LfList out = {NULL, 0, 0};
    const LfShape inner = shape_inc_additional(shape);
    for (size_t i = 0; i < args->len; i++) {
        const LfPair *pr = &args->pairs[i];
        const LfShape sh = shape_reset(inner);
        const void *a = upd_lead(ctx, elem, fmt(ctx, pr->value, sh), ft_append(toks1(ctx, indent_trivia(ctx, sh))));
        const LfTokens multi = trailing_comments_search(ctx, elem, a, LF_CS_MULTILINE);
        const LfTokens single = trailing_comments_search(ctx, elem, a, LF_CS_SINGLE);
        a = upd_trail(ctx, elem, a, ft_replace(multi));
        LfTokenRef p;
        memset(&p, 0, sizeof p);
        if (pr->has_punct) {
            LfTokenRef sym = fmt_symbol(ctx, &pr->punct, ",", sh);
            LfTokBuf tt = {NULL, 0, 0};
            for (size_t k = 0; k < sym.leading.len; k++)
                if (lf_token_is_comment(&sym.leading.items[k])) {
                    tb_push(ctx, &tt, newline_tok());
                    tb_push(ctx, &tt, indent_trivia(ctx, sh));
                    tb_push(ctx, &tt, sym.leading.items[k]);
                }
            tb_append(ctx, &tt, single);
            tb_push(ctx, &tt, newline_tok());
            sym.leading = kNoToks;
            toks_append(ctx, &sym.trailing, tb_done(&tt));
            p = sym;
        } else {
            // StyLua's phantom comma: just the newline (with any moved comments before it).
            p.leading = single;
            p.tok = newline_tok();
        }
        list_push(ctx, &out, a, &p);
    }
    out_parens->open = open;
    out_parens->close = close;
    *out_list = out;
}

// ---- context.rs: stylua: ignore -----------------------------------------------------------

// Calls fn for each trimmed line of each comment in `leading`; stops when it returns true.
static bool comment_lines(LfTokens leading, bool (*fn)(StrView line, void *ud), void *ud) {
    for (size_t i = 0; i < leading.len; i++) {
        const LfToken *t = &leading.items[i];
        if (!lf_token_is_comment(t)) continue;
        const StrView s = t->text;
        size_t j = 0;
        while (j < s.len) {
            const size_t e = sv_find_char(s, '\n', j);
            StrView l;
            if (e == SV_NPOS) {
                l = sv_make(s.ptr + j, s.len - j);
            } else {
                l = sv_make(s.ptr + j, e - j);
                if (l.len && l.ptr[l.len - 1] == '\r') l.len--;
            }
            size_t a = 0, b = l.len;
            while (a < b && (l.ptr[a] == ' ' || l.ptr[a] == '\t' || l.ptr[a] == '\r')) a++;
            while (b > a && (l.ptr[b - 1] == ' ' || l.ptr[b - 1] == '\t' || l.ptr[b - 1] == '\r')) b--;
            if (fn(sv_make(l.ptr + a, b - a), ud)) return true;
            if (e == SV_NPOS) break;
            j = e + 1;
        }
    }
    return false;
}

static bool toggle_line(StrView l, void *ud) {
    LfCtx *c = ud;
    if (sv_eq_cstr(l, "stylua: ignore start")) c->formatting_disabled = true;
    if (sv_eq_cstr(l, "stylua: ignore end")) c->formatting_disabled = false;
    return false;
}

LfCtx check_toggle_formatting(const LfCtx *ctx, LfTokens leading) {
    LfCtx c = *ctx;
    comment_lines(leading, toggle_line, &c);
    return c;
}

static bool ignore_line(StrView l, void *ud) {
    (void)ud;
    return sv_eq_cstr(l, "stylua: ignore");
}

bool should_format_node_skip(const LfCtx *ctx, LfTokens leading) {
    if (ctx->formatting_disabled) return true;
    return comment_lines(leading, ignore_line, NULL);
}

// ---- assignment.rs ---------------------------------------------------------------------

size_t calculate_hang_level(const LfExpr *e) {
    switch (e->kind) {
    case LF_EK_PAREN:
        return LF_NO_HANG;
    case LF_EK_UNARY:
        return calculate_hang_level(e->rhs);
    default:
        return 1;
    }
}

LfList hang_punctuated_list(const LfCtx *ctx, const LfList *p, LfShape shape) {
    LfList out = {NULL, 0, 0};
    for (size_t idx = 0; idx < p->len; idx++) {
        const LfPair *pr = &p->pairs[idx];
        const LfExpr *v = hang_expression(ctx, pr->value, shape, calculate_hang_level(pr->value));
        if (idx != 0) v = upd_lead(ctx, LF_N_EXPR, v, ft_append(toks1(ctx, indent_trivia(ctx, shape))));
        if (pr->has_punct) {
            LfTokenRef s = fmt_symbol(ctx, &pr->punct, ",", shape);
            toks_push(ctx, &s.trailing, newline_tok());
            list_push(ctx, &out, v, &s);
        } else {
            list_push(ctx, &out, v, NULL);
        }
    }
    return out;
}

LfTokenRef hang_equal_token(const LfCtx *ctx, const LfTokenRef *eq, LfShape shape, bool indent_first_item) {
    LfTokBuf trail = {NULL, 0, 0};
    for (size_t i = 0; i < eq->trailing.len; i++)
        if (lf_token_is_comment(&eq->trailing.items[i])) {
            tb_push(ctx, &trail, lf_spaces(ctx, 1));
            tb_push(ctx, &trail, eq->trailing.items[i]);
        }
    tb_push(ctx, &trail, newline_tok());
    if (indent_first_item) tb_push(ctx, &trail, indent_trivia(ctx, shape_inc_additional(shape)));
    LfTokenRef r = *eq;
    r.trailing = tb_done(&trail);
    return r;
}

static bool is_complex_function_call(const LfFunctionCall *c) {
    for (size_t i = 0; i < c->nsuffixes; i++) {
        const LfSuffix *s = &c->suffixes[i];
        if (!lf_suffix_is_call(s) || s->args.kind != LF_ARGS_PARENS) continue;
        int count = 0;
        bool fn = false;
        for (size_t k = 0; k < s->args.args.len; k++) {
            const LfExpr *v = s->args.args.pairs[k].value;
            if (v->kind == LF_EK_FUNCTION) {
                fn = true;
                break;
            }
            if (v->kind == LF_EK_TABLE) count++;
        }
        if (fn || count > 1) return true;
    }
    return false;
}

static bool prevent_equals_hanging(const LfExpr *e) {
    if (e->kind == LF_EK_FUNCTION) return true;
    if (e->kind == LF_EK_CALL) return is_complex_function_call(e->call);
    return false;
}

LfTokens indented_comments(const LfCtx *ctx, LfTokens comments, LfShape shape) {
    LfTokBuf out = {NULL, 0, 0};
    for (size_t i = 0; i < comments.len; i++) {
        tb_push(ctx, &out, indent_trivia(ctx, shape));
        tb_push(ctx, &out, comments.items[i]);
        tb_push(ctx, &out, newline_tok());
    }
    tb_push(ctx, &out, indent_trivia(ctx, shape));
    return tb_done(&out);
}

void hang_at_equals_due_to_comments(const LfCtx *ctx, const LfTokenRef *eq, const LfExpr *e, LfShape shape,
                                    LfTokenRef *out_eq, const LfExpr **out_e) {
    const LfTokenRef equal = hang_equal_token(ctx, eq, shape, false);
    const LfShape sh = shape_inc_additional(shape_reset(shape));
    const LfExpr *stripped_e = upd_trivia(ctx, LF_N_EXPR, e, ft_replace(kNoToks), ft_replace(kNoToks));
    const LfExpr *ex = expr_has_inline_comments(stripped_e) ? hang_expression(ctx, e, sh, LF_NO_HANG)
                                                            : format_expression(ctx, e, sh);
    LfTokens comments;
    const LfExpr *stripped = take_leading_comments(ctx, LF_N_EXPR, ex, &comments);
    ex = upd_lead(ctx, LF_N_EXPR, stripped, ft_replace(indented_comments(ctx, comments, sh)));
    *out_eq = equal;
    *out_e = ex;
}

static const void *fmt_expr_fn(const LfCtx *ctx, const void *v, LfShape s) { return format_expression(ctx, v, s); }
static const void *fmt_var_fn(const LfCtx *ctx, const void *v, LfShape s) { return format_var(ctx, v, s); }
static const void *fmt_tok_fn(const LfCtx *ctx, const void *v, LfShape s) {
    LfTokenRef *r = lf_new(ctx, sizeof *r);
    *r = format_token_ref(ctx, v, s);
    return r;
}

static void attempt_assignment_tactics(const LfCtx *ctx, const LfList *exprs, LfShape shape,
                                       const LfTokenRef *equal_token, LfList *out_list, LfTokenRef *out_eq) {
    if (exprs->len > 1) {
        const LfTokenRef hanging_equal = hang_equal_token(ctx, equal_token, shape, true);
        const LfShape hanging_shape = shape_inc_additional(shape_reset(shape));
        const LfList expr_list = format_punctuated(ctx, exprs, LF_N_EXPR, shape_infinite(hanging_shape), fmt_expr_fn);
        if (punctuated_inline_comments(ctx, exprs, LF_N_EXPR, true) ||
            shape_over(shape_take_first(hanging_shape, lf_node_lines(ctx, LF_N_LIST_EXPR, &expr_list, true, true)))) {
            const LfList multi =
                format_punctuated_multiline(ctx, exprs, LF_N_EXPR, hanging_shape, fmt_expr_fn, LF_NO_HANG);
            LfList out = {NULL, 0, 0};
            for (size_t idx = 0; idx < multi.len; idx++) {
                const LfPair *formatted = &multi.pairs[idx];
                const LfExpr *original = exprs->pairs[idx].value;
                const LfShape sh = shape_reset(hanging_shape);
                if (expr_has_inline_comments(formatted->value) ||
                    shape_over(shape_take_first(sh, lf_node_lines(ctx, LF_N_EXPR, formatted->value, true, false)))) {
                    const LfExpr *e = hang_expression(ctx, original, sh, calculate_hang_level(original));
                    if (idx != 0) e = prepend_newline_indent(ctx, LF_N_EXPR, e, sh);
                    list_push(ctx, &out, e, formatted->has_punct ? &formatted->punct : NULL);
                } else {
                    list_push_pair(ctx, &out, formatted);
                }
            }
            *out_list = out;
            *out_eq = hanging_equal;
            return;
        }
        *out_list = expr_list;
        *out_eq = hanging_equal;
        return;
    }
    const LfExpr *expression = exprs->pairs[0].value;
    if (token_contains_comments(equal_token) || has_leading_comments(LF_N_EXPR, expression, LF_CS_SINGLE)) {
        const LfExpr *ex;
        hang_at_equals_due_to_comments(ctx, equal_token, expression, shape, out_eq, &ex);
        LfList l = {NULL, 0, 0};
        list_push(ctx, &l, ex, NULL);
        *out_list = l;
        return;
    }
    const LfList expr_list = format_punctuated(ctx, exprs, LF_N_EXPR, shape, fmt_expr_fn);
    const LfShape formatting_shape =
        shape_take_first(shape, lf_node_lines(ctx, LF_N_LIST_EXPR, &expr_list, false, true));
    if (can_hang_expression(expression)) {
        const LfList hanging = hang_punctuated_list(ctx, exprs, shape);
        const LfShape hanging_shape = shape_take_first(shape, lf_node_lines(ctx, LF_N_LIST_EXPR, &hanging, true, true));
        if (expr_has_inline_comments(expression) || shape_used(hanging_shape) < shape_used(formatting_shape)) {
            *out_list = hanging;
            *out_eq = *equal_token;
            return;
        }
        *out_list = expr_list;
        *out_eq = *equal_token;
        return;
    }
    if (prevent_equals_hanging(expression)) {
        *out_list = expr_list;
        *out_eq = *equal_token;
        return;
    }
    const LfTokenRef hanging_equal = hang_equal_token(ctx, equal_token, shape, true);
    LfShape eq_shape = shape_inc_additional(shape_reset(shape));
    const LfList hanging_list = format_punctuated(ctx, exprs, LF_N_EXPR, eq_shape, fmt_expr_fn);
    eq_shape = shape_take_first(eq_shape, lf_node_lines(ctx, LF_N_LIST_EXPR, &hanging_list, false, true));
    if ((!shape_over(eq_shape) && lf_node_lines(ctx, LF_N_LIST_EXPR, &hanging_list, false, false).count + 1 <
                                      lf_node_lines(ctx, LF_N_LIST_EXPR, &expr_list, false, false).count) ||
        shape_over(formatting_shape)) {
        *out_list = hanging_list;
        *out_eq = hanging_equal;
        return;
    }
    *out_list = expr_list;
    *out_eq = *equal_token;
}

static const LfStmt *format_assignment_no_trivia(const LfCtx *ctx, const LfStmt *a, LfShape shape) {
    const bool contains = token_contains_comments(&a->equal) || punctuated_inline_comments(ctx, &a->exprs, LF_N_EXPR, true);
    LfList var_list = try_format_punctuated(ctx, &a->vars, LF_N_VAR, shape_infinite(shape), fmt_var_fn, 1);
    LfTokenRef equal = fmt_symbol(ctx, &a->equal, " = ", shape);
    LfList expr_list = format_punctuated(ctx, &a->exprs, LF_N_EXPR, shape_infinite(shape), fmt_expr_fn);
    if (has_trailing_comments(LF_N_LIST_VAR, &var_list, LF_CS_SINGLE)) {
        shape = shape_add(shape_inc_additional(shape_reset(shape)), 2);
        equal = prepend_newline_indent_tok(ctx, &equal, shape);
    }
    const LfShape singleline = shape_add(shape, lf_len(LF_N_LIST_VAR, &var_list, true, false) + 3 +
                                                    lf_len(LF_N_LIST_EXPR, &expr_list, false, true));
    if (contains || shape_over(singleline)) {
        var_list = try_format_punctuated(ctx, &a->vars, LF_N_VAR, shape, fmt_var_fn, 1);
        const LfShape sh = shape_add(shape, lf_len(LF_N_LIST_VAR, &var_list, true, false) + 3);
        LfList el;
        LfTokenRef eq;
        attempt_assignment_tactics(ctx, &a->exprs, sh, &equal, &el, &eq);
        expr_list = el;
        equal = eq;
    }
    LfStmt *s = lf_new(ctx, sizeof *s);
    s->kind = LF_SK_ASSIGNMENT;
    s->vars = var_list;
    s->has_equal = true;
    s->equal = equal;
    s->exprs = expr_list;
    return s;
}

static const LfAttribute *format_attribute(const LfCtx *ctx, const LfAttribute *a, LfShape shape) {
    LfAttribute *r = lf_new(ctx, sizeof *r);
    r->brackets = format_contained_span(ctx, &a->brackets, shape);
    toks_push(ctx, &r->brackets.open.leading, lf_spaces(ctx, 1));
    r->name = format_token_ref(ctx, &a->name, shape);
    return r;
}

static void push_attr(const LfCtx *ctx, LfStmt *s, const LfAttribute *at) {
    if (s->nattributes == s->attributes_cap) {
        const size_t ncap = s->attributes_cap ? s->attributes_cap * 2 : 4;
        const LfAttribute **n = arena_alloc(lf_arena(ctx), xmul(ncap, sizeof *n));
        if (s->nattributes) memcpy(n, s->attributes, s->nattributes * sizeof *n);
        s->attributes = n;
        s->attributes_cap = ncap;
    }
    s->attributes[s->nattributes++] = at;
}

static const LfStmt *format_local_assignment_no_trivia(const LfCtx *ctx, const LfStmt *a, LfShape shape) {
    LfStmt *s = lf_new(ctx, sizeof *s);
    s->kind = LF_SK_LOCAL;
    if (a->exprs.len == 0) {
        s->local_token = fmt_symbol(ctx, &a->local_token, "local ", shape);
        const LfShape sh = shape_add(shape, 6);
        s->names = try_format_punctuated(ctx, &a->names, LF_N_TOKREF, sh, fmt_tok_fn, 1);
        for (size_t k = 0; k < a->nattributes; k++)
            push_attr(ctx, s, a->attributes[k] ? format_attribute(ctx, a->attributes[k], sh) : NULL);
        return s;
    }
    const bool contains = (a->has_equal && token_contains_comments(&a->equal)) ||
                          punctuated_inline_comments(ctx, &a->exprs, LF_N_EXPR, true);
    s->local_token = fmt_symbol(ctx, &a->local_token, "local ", shape);
    LfList names = try_format_punctuated(ctx, &a->names, LF_N_TOKREF, shape_infinite(shape), fmt_tok_fn, 1);
    LfTokenRef equal = fmt_symbol(ctx, &a->equal, " = ", shape);
    LfList expr_list = format_punctuated(ctx, &a->exprs, LF_N_EXPR, shape_infinite(shape), fmt_expr_fn);
    size_t attr_len = 0;
    for (size_t k = 0; k < a->nattributes; k++) {
        push_attr(ctx, s, a->attributes[k] ? format_attribute(ctx, a->attributes[k], shape) : NULL);
        if (s->attributes[s->nattributes - 1]) attr_len += lf_len(LF_N_ATTR, s->attributes[s->nattributes - 1], false, false);
    }
    if (has_trailing_comments(LF_N_LIST_TOKREF, &names, LF_CS_SINGLE)) {
        shape = shape_add(shape_inc_additional(shape_reset(shape)), 2);
        equal = prepend_newline_indent_tok(ctx, &equal, shape);
    }
    const LfShape singleline = shape_add(shape, lf_len(LF_N_LIST_TOKREF, &names, true, false) + 6 + 3 + attr_len +
                                                    lf_len(LF_N_LIST_EXPR, &expr_list, false, true));
    if (contains || shape_over(singleline)) {
        names = try_format_punctuated(ctx, &a->names, LF_N_TOKREF, shape, fmt_tok_fn, 1);
        const LfShape sh = shape_add(shape, lf_len(LF_N_LIST_TOKREF, &names, true, false) + 6 + 3 + attr_len);
        LfList el;
        LfTokenRef eq;
        attempt_assignment_tactics(ctx, &a->exprs, sh, &equal, &el, &eq);
        expr_list = el;
        equal = eq;
    }
    s->names = names;
    s->has_equal = true;
    s->equal = equal;
    s->exprs = expr_list;
    return s;
}

// ---- stmt.rs --------------------------------------------------------------------

const LfExpr *remove_condition_parentheses(const LfCtx *ctx, const LfExpr *e) {
    if (e->kind != LF_EK_PAREN) return e;
    const LfTokens comments = trailing_comments(ctx, LF_N_EXPR, e);
    return upd_trail(ctx, LF_N_EXPR, e->rhs, ft_append(comments));
}

static LfTokens one_newline(const LfCtx *ctx) { return toks1(ctx, newline_tok()); }

static const LfStmt *format_do_block(const LfCtx *ctx, const LfStmt *d, LfShape shape) {
    LfStmt *s = lf_new(ctx, sizeof *s);
    s->kind = LF_SK_DO;
    s->first = fmt_symbol(ctx, &d->first, "do", shape);
    toks_push(ctx, &s->first.leading, indent_trivia(ctx, shape));
    toks_push(ctx, &s->first.trailing, newline_tok());
    LfBlock *b = lf_new(ctx, sizeof *b);
    *b = format_block(ctx, d->block, shape_inc_block(shape_reset(shape)));
    s->block = b;
    s->end_token = format_end_token(ctx, &d->end_token, LF_END_INDENT_COMMENTS, shape);
    toks_push(ctx, &s->end_token.leading, indent_trivia(ctx, shape));
    toks_push(ctx, &s->end_token.trailing, newline_tok());
    return s;
}

static bool hug_generic_for(const LfList *exprs) {
    if (exprs->len != 1) return false;
    const LfExpr *e = exprs->pairs[0].value;
    if (has_leading_comments(LF_N_EXPR, e, LF_CS_ALL) || has_trailing_comments(LF_N_EXPR, e, LF_CS_ALL)) return false;
    if (e->kind != LF_EK_CALL) return false;
    if (e->call->nsuffixes != 1) return false;
    const LfSuffix *s = &e->call->suffixes[0];
    if (s->kind != LF_SUFFIX_ANON) return false;
    if (s->args.kind == LF_ARGS_TABLE) return true;
    if (s->args.kind == LF_ARGS_PARENS)
        return s->args.args.len == 1 && ((const LfExpr *)s->args.args.pairs[0].value)->kind == LF_EK_TABLE;
    return false;
}

static const LfBlock *boxed_block(const LfCtx *ctx, LfBlock b) {
    LfBlock *p = lf_new(ctx, sizeof *p);
    *p = b;
    return p;
}

static const LfStmt *format_generic_for(const LfCtx *ctx, const LfStmt *g, LfShape shape) {
    const LfTokens leading = toks1(ctx, indent_trivia(ctx, shape));
    LfTokenRef for_token = fmt_symbol(ctx, &g->first, "for ", shape);
    toks_append(ctx, &for_token.leading, leading);
    shape = shape_add(shape, 4);
    const LfList singleline_names = format_punctuated(ctx, &g->names, LF_N_TOKREF, shape, fmt_tok_fn);
    const LfShape singleline_shape =
        shape_take_first(shape, lf_node_lines(ctx, LF_N_LIST_TOKREF, &singleline_names, false, false));
    const bool names_multiline = contains_comments(LF_N_LIST_TOKREF, &g->names) ||
                                 spans_multiple_lines(ctx, LF_N_LIST_TOKREF, &singleline_names) ||
                                 shape_over(singleline_shape);
    if (names_multiline) {
        for_token = fmt_symbol(ctx, &g->first, "for", shape);
        toks_append(ctx, &for_token.leading, leading);
    }
    LfList names;
    if (names_multiline) {
        const LfShape sh = shape_inc_additional(shape_reset(shape));
        names = format_punctuated_multiline(ctx, &g->names, LF_N_TOKREF, sh, fmt_tok_fn, LF_NO_HANG);
        names = *(const LfList *)upd_lead(ctx, LF_N_LIST_TOKREF, &names,
                                          ft_append(toks2(ctx, newline_tok(), indent_trivia(ctx, sh))));
    } else {
        names = singleline_names;
    }
    shape = names_multiline ? shape_add(shape_reset(shape), 3) : shape_add(singleline_shape, 4);
    const LfList singleline_expr = format_punctuated(ctx, &g->exprs, LF_N_EXPR, shape, fmt_expr_fn);
    const LfShape singleline_expr_shape =
        shape_take_first(shape, lf_node_lines(ctx, LF_N_LIST_EXPR, &singleline_expr, false, false));
    const bool expr_multiline =
        (has_trailing_comments(LF_N_TOKREF, &g->in_token, LF_CS_ALL) || contains_comments(LF_N_LIST_EXPR, &g->exprs) ||
         spans_multiple_lines(ctx, LF_N_LIST_EXPR, &singleline_expr) || shape_over(singleline_expr_shape)) &&
        !hug_generic_for(&g->exprs);
    LfTokenRef in_token;
    if (names_multiline) {
        in_token = fmt_symbol(ctx, &g->in_token, expr_multiline ? "in" : "in ", shape);
        toks_push(ctx, &in_token.leading, newline_tok());
        toks_push(ctx, &in_token.leading, indent_trivia(ctx, shape));
    } else {
        in_token = fmt_symbol(ctx, &g->in_token, expr_multiline ? " in" : " in ", shape);
    }
    LfList expr_list;
    if (expr_multiline) {
        const LfShape sh = shape_inc_additional(shape_reset(shape));
        expr_list = format_punctuated_multiline(ctx, &g->exprs, LF_N_EXPR, sh, fmt_expr_fn, LF_NO_HANG);
        expr_list = *(const LfList *)prepend_newline_indent(ctx, LF_N_LIST_EXPR, &expr_list, sh);
    } else {
        expr_list = singleline_expr;
    }
    LfTokenRef do_token;
    if (expr_multiline) {
        do_token = fmt_symbol(ctx, &g->do_token, "do", shape);
        toks_push(ctx, &do_token.leading, newline_tok());
        toks_push(ctx, &do_token.leading, indent_trivia(ctx, shape));
    } else {
        do_token = fmt_symbol(ctx, &g->do_token, " do", shape);
    }
    toks_push(ctx, &do_token.trailing, newline_tok());
    LfStmt *s = lf_new(ctx, sizeof *s);
    s->kind = LF_SK_GENERIC_FOR;
    s->first = for_token;
    s->names = names;
    s->in_token = in_token;
    s->exprs = expr_list;
    s->do_token = do_token;
    s->block = boxed_block(ctx, format_block(ctx, g->block, shape_inc_block(shape_reset(shape))));
    s->end_token = format_end_token(ctx, &g->end_token, LF_END_INDENT_COMMENTS, shape);
    toks_append(ctx, &s->end_token.leading, leading);
    toks_push(ctx, &s->end_token.trailing, newline_tok());
    return s;
}

static bool should_indent_further(LfTokens trivia, LfShape shape) {
    const size_t current = shape.indent.block + shape.indent.additional;
    for (size_t i = 0; i + 1 < trivia.len; i++) {
        const LfToken *t = &trivia.items[i];
        if (t->type != LF_TT_WHITESPACE || !lf_token_is_comment(&trivia.items[i + 1])) continue;
        size_t tabs = 0, spaces = 0;
        for (size_t k = t->text.len; k-- > 0;) {
            const char c = t->text.ptr[k];
            if (c == '\n' || c == '\r') break;
            if (c == '\t') tabs++;
            if (c == ' ') spaces++;
        }
        const size_t level = tabs ? tabs : spaces / shape.indent.width;
        if (level > current) return true;
    }
    return false;
}

static LfElseIf format_else_if(const LfCtx *ctx, const LfElseIf *ei, LfShape shape) {
    shape = shape_reset(shape);
    const LfExpr *condition = remove_condition_parentheses(ctx, ei->cond);
    const LfEndTokenType ett =
        should_indent_further(ei->elseif_token.leading, shape) ? LF_END_INDENT_COMMENTS : LF_END_INLINE_COMMENTS;
    LfTokenRef elseif_token = format_end_token(ctx, &ei->elseif_token, ett, shape);
    const LfExpr *singleline_condition = format_expression(ctx, condition, shape_add(shape, 7));
    const LfTokenRef singleline_then = fmt_symbol(ctx, &ei->then_token, " then", shape);
    const LfShape singleline_shape = shape_add(shape, 7 + 5 + lf_len(LF_N_EXPR, singleline_condition, true, true));
    const bool multiline = shape_over(singleline_shape) ||
                           has_trailing_comments(LF_N_TOKREF, &ei->elseif_token, LF_CS_ALL) ||
                           has_leading_comments(LF_N_TOKREF, &ei->then_token, LF_CS_ALL) ||
                           contains_comments(LF_N_EXPR, condition);
    toks_push(ctx, &elseif_token.trailing, multiline ? newline_tok() : lf_spaces(ctx, 1));
    toks_push(ctx, &elseif_token.leading, indent_trivia(ctx, shape));
    LfElseIf r;
    memset(&r, 0, sizeof r);
    r.elseif_token = elseif_token;
    if (multiline) {
        const LfShape sh = shape_inc_additional(shape_reset(shape));
        r.cond = upd_lead(ctx, LF_N_EXPR, hang_expression_trailing_newline(ctx, condition, sh, LF_NO_HANG),
                          ft_append(toks1(ctx, indent_trivia(ctx, sh))));
        r.then_token = format_end_token(ctx, &ei->then_token, LF_END_INDENT_COMMENTS, shape);
        toks_push(ctx, &r.then_token.leading, indent_trivia(ctx, shape));
    } else {
        r.cond = singleline_condition;
        r.then_token = singleline_then;
    }
    toks_push(ctx, &r.then_token.trailing, newline_tok());
    r.block = format_block(ctx, &ei->block, shape_inc_block(shape_reset(shape)));
    return r;
}

static const LfStmt *format_if(const LfCtx *ctx, const LfStmt *n, LfShape shape) {
    const LfExpr *condition = remove_condition_parentheses(ctx, n->cond);
    const LfTokenRef singleline_if = fmt_symbol(ctx, &n->first, "if ", shape);
    const LfExpr *singleline_condition = format_expression(ctx, condition, shape_add(shape_add(shape, 3), 5));
    const LfTokenRef singleline_then = fmt_symbol(ctx, &n->do_token, " then", shape);
    const LfShape singleline_shape = shape_add(shape, 3 + 5 + lf_len(LF_N_EXPR, singleline_condition, true, true));
    const bool multiline = shape_over(singleline_shape) || has_trailing_comments(LF_N_TOKREF, &n->first, LF_CS_ALL) ||
                           has_leading_comments(LF_N_TOKREF, &n->do_token, LF_CS_ALL) ||
                           contains_comments(LF_N_EXPR, condition);
    LfStmt *s = lf_new(ctx, sizeof *s);
    s->kind = LF_SK_IF;
    if (multiline) {
        s->first = fmt_symbol(ctx, &n->first, "if", shape);
        toks_push(ctx, &s->first.trailing, newline_tok());
    } else {
        s->first = singleline_if;
    }
    toks_push(ctx, &s->first.leading, indent_trivia(ctx, shape));
    if (multiline) {
        const LfShape sh = shape_inc_additional(shape_reset(shape));
        s->cond = upd_lead(ctx, LF_N_EXPR, hang_expression_trailing_newline(ctx, condition, sh, LF_NO_HANG),
                           ft_append(toks1(ctx, indent_trivia(ctx, sh))));
        s->do_token = format_end_token(ctx, &n->do_token, LF_END_INDENT_COMMENTS, shape);
        toks_push(ctx, &s->do_token.leading, indent_trivia(ctx, shape));
    } else {
        s->cond = singleline_condition;
        s->do_token = singleline_then;
    }
    toks_push(ctx, &s->do_token.trailing, newline_tok());
    s->block = boxed_block(ctx, format_block(ctx, n->block, shape_inc_block(shape_reset(shape))));
    s->end_token = format_end_token(ctx, &n->end_token, LF_END_INDENT_COMMENTS, shape);
    toks_push(ctx, &s->end_token.leading, indent_trivia(ctx, shape));
    toks_push(ctx, &s->end_token.trailing, newline_tok());
    if (n->nelseifs) {
        s->elseifs = arena_alloc(lf_arena(ctx), xmul(n->nelseifs, sizeof *s->elseifs));
        s->elseifs_cap = n->nelseifs;
        for (size_t k = 0; k < n->nelseifs; k++) s->elseifs[s->nelseifs++] = format_else_if(ctx, &n->elseifs[k], shape);
    }
    if (n->has_else) {
        const LfEndTokenType ett =
            should_indent_further(n->else_token.leading, shape) ? LF_END_INDENT_COMMENTS : LF_END_INLINE_COMMENTS;
        LfTokenRef et = format_end_token(ctx, &n->else_token, ett, shape);
        toks_push(ctx, &et.leading, indent_trivia(ctx, shape));
        toks_push(ctx, &et.trailing, newline_tok());
        s->has_else = true;
        s->else_token = et;
        s->else_block = boxed_block(ctx, format_block(ctx, n->else_block, shape_inc_block(shape_reset(shape))));
    }
    return s;
}

static const LfStmt *format_numeric_for(const LfCtx *ctx, const LfStmt *n, LfShape shape) {
    LfStmt *s = lf_new(ctx, sizeof *s);
    s->kind = LF_SK_NUMERIC_FOR;
    s->first = fmt_symbol(ctx, &n->first, "for ", shape);
    toks_push(ctx, &s->first.leading, indent_trivia(ctx, shape));
    s->index_var = format_token_ref(ctx, &n->index_var, shape);
    s->has_equal = true;
    s->equal = fmt_symbol(ctx, &n->equal, " = ", shape);
    s->cond = format_expression(ctx, n->cond, shape);
    s->comma1 = fmt_symbol(ctx, &n->comma1, ", ", shape);
    s->limit = format_expression(ctx, n->limit, shape);
    if (n->has_comma2) {
        s->has_comma2 = true;
        s->comma2 = fmt_symbol(ctx, &n->comma2, ", ", shape);
        s->step = format_expression(ctx, n->step, shape);
    }
    s->do_token = fmt_symbol(ctx, &n->do_token, " do", shape);
    toks_push(ctx, &s->do_token.trailing, newline_tok());
    s->block = boxed_block(ctx, format_block(ctx, n->block, shape_inc_block(shape_reset(shape))));
    s->end_token = format_end_token(ctx, &n->end_token, LF_END_INDENT_COMMENTS, shape);
    toks_push(ctx, &s->end_token.leading, indent_trivia(ctx, shape));
    toks_push(ctx, &s->end_token.trailing, newline_tok());
    return s;
}

static const LfStmt *format_repeat(const LfCtx *ctx, const LfStmt *n, LfShape shape) {
    LfStmt *s = lf_new(ctx, sizeof *s);
    s->kind = LF_SK_REPEAT;
    s->first = fmt_symbol(ctx, &n->first, "repeat", shape);
    toks_push(ctx, &s->first.leading, indent_trivia(ctx, shape));
    toks_push(ctx, &s->first.trailing, newline_tok());
    s->block = boxed_block(ctx, format_block(ctx, n->block, shape_inc_block(shape_reset(shape))));
    s->end_token = fmt_symbol(ctx, &n->end_token, "until ", shape);
    toks_push(ctx, &s->end_token.leading, indent_trivia(ctx, shape));
    const LfExpr *condition = remove_condition_parentheses(ctx, n->cond);
    const LfShape singleline_shape = shape_add(shape, 6 + lf_len(LF_N_EXPR, condition, true, true));
    const bool multiline = shape_over(singleline_shape) || expr_has_inline_comments(condition);
    shape = shape_add(shape, 6);
    if (multiline) {
        s->cond = hang_expression_trailing_newline(ctx, condition, shape_inc_additional(shape), LF_NO_HANG);
    } else {
        s->cond = upd_trail(ctx, LF_N_EXPR, format_expression(ctx, condition, shape), ft_append(one_newline(ctx)));
    }
    return s;
}

static const LfStmt *format_while(const LfCtx *ctx, const LfStmt *n, LfShape shape) {
    const LfExpr *condition = remove_condition_parentheses(ctx, n->cond);
    const LfTokenRef singleline_while = fmt_symbol(ctx, &n->first, "while ", shape);
    const LfExpr *singleline_condition = format_expression(ctx, condition, shape_add(shape, 6));
    const LfTokenRef singleline_do = fmt_symbol(ctx, &n->do_token, " do", shape);
    const LfShape singleline_shape = shape_add(shape, 6 + 3 + lf_len(LF_N_EXPR, singleline_condition, true, true));
    const bool multiline = shape_over(singleline_shape) || has_trailing_comments(LF_N_TOKREF, &n->first, LF_CS_ALL) ||
                           has_leading_comments(LF_N_TOKREF, &n->do_token, LF_CS_ALL) ||
                           contains_comments(LF_N_EXPR, condition);
    LfStmt *s = lf_new(ctx, sizeof *s);
    s->kind = LF_SK_WHILE;
    if (multiline) {
        s->first = fmt_symbol(ctx, &n->first, "while", shape);
        toks_push(ctx, &s->first.trailing, newline_tok());
    } else {
        s->first = singleline_while;
    }
    toks_push(ctx, &s->first.leading, indent_trivia(ctx, shape));
    if (multiline) {
        const LfShape sh = shape_inc_additional(shape_reset(shape));
        s->cond = upd_lead(ctx, LF_N_EXPR, hang_expression_trailing_newline(ctx, condition, sh, LF_NO_HANG),
                           ft_append(toks1(ctx, indent_trivia(ctx, sh))));
        s->do_token = format_end_token(ctx, &n->do_token, LF_END_INDENT_COMMENTS, shape);
        toks_push(ctx, &s->do_token.leading, indent_trivia(ctx, shape));
    } else {
        s->cond = singleline_condition;
        s->do_token = singleline_do;
    }
    toks_push(ctx, &s->do_token.trailing, newline_tok());
    s->block = boxed_block(ctx, format_block(ctx, n->block, shape_inc_block(shape_reset(shape))));
    s->end_token = format_end_token(ctx, &n->end_token, LF_END_INDENT_COMMENTS, shape);
    toks_push(ctx, &s->end_token.leading, indent_trivia(ctx, shape));
    toks_push(ctx, &s->end_token.trailing, newline_tok());
    return s;
}

static LfFunctionName format_function_name(const LfCtx *ctx, const LfFunctionName *n, LfShape shape) {
    LfFunctionName r;
    memset(&r, 0, sizeof r);
    for (size_t i = 0; i < n->names.len; i++) {
        const LfPair *pr = &n->names.pairs[i];
        LfTokenRef *v = lf_new(ctx, sizeof *v);
        *v = format_token_ref(ctx, pr->value, shape);
        if (pr->has_punct) {
            const LfTokenRef d = fmt_symbol(ctx, &pr->punct, ".", shape);
            list_push(ctx, &r.names, v, &d);
        } else {
            list_push(ctx, &r.names, v, NULL);
        }
    }
    if (n->has_method) {
        r.has_method = true;
        r.method_colon = fmt_symbol(ctx, &n->method_colon, ":", shape);
        r.method_name = format_token_ref(ctx, &n->method_name, shape);
    }
    return r;
}

static const LfStmt *format_function_declaration(const LfCtx *ctx, const LfStmt *n, LfShape shape) {
    LfStmt *s = lf_new(ctx, sizeof *s);
    s->kind = LF_SK_FUNCTION_DECL;
    s->first = fmt_symbol(ctx, &n->first, "function ", shape);
    toks_push(ctx, &s->first.leading, indent_trivia(ctx, shape));
    // SpaceAfterFunctionNames::Never: an empty whitespace token after the name.
    const LfFunctionName fname = format_function_name(ctx, &n->fname, shape);
    s->fname = *(const LfFunctionName *)upd_trail(ctx, LF_N_FNAME, &fname, ft_append(toks1(ctx, lf_spaces(ctx, 0))));
    const LfShape sh = shape_add(shape, 9 + lf_len(LF_N_FNAME, &s->fname, true, true));
    s->body = upd_trail(ctx, LF_N_BODY, format_function_body(ctx, n->body, sh), ft_append(one_newline(ctx)));
    return s;
}

static const LfStmt *format_local_function(const LfCtx *ctx, const LfStmt *n, LfShape shape) {
    LfStmt *s = lf_new(ctx, sizeof *s);
    s->kind = LF_SK_LOCAL_FUNCTION;
    s->local_token = fmt_symbol(ctx, &n->local_token, "local ", shape);
    toks_push(ctx, &s->local_token.leading, indent_trivia(ctx, shape));
    s->function_token = fmt_symbol(ctx, &n->function_token, "function ", shape);
    s->name = format_token_ref(ctx, &n->name, shape);
    toks_push(ctx, &s->name.trailing, lf_spaces(ctx, 0));
    const LfShape sh = shape_add(shape, 6 + 9 + lf_len(LF_N_TOKREF, &s->name, true, true));
    s->body = upd_trail(ctx, LF_N_BODY, format_function_body(ctx, n->body, sh), ft_append(one_newline(ctx)));
    return s;
}

static const LfStmt *format_goto(const LfCtx *ctx, const LfStmt *n, LfShape shape) {
    LfStmt *s = lf_new(ctx, sizeof *s);
    s->kind = LF_SK_GOTO;
    s->first = fmt_symbol(ctx, &n->first, "goto ", shape);
    toks_push(ctx, &s->first.leading, indent_trivia(ctx, shape));
    s->name = format_token_ref(ctx, &n->name, shape);
    toks_push(ctx, &s->name.trailing, newline_tok());
    return s;
}

static const LfStmt *format_label(const LfCtx *ctx, const LfStmt *n, LfShape shape) {
    LfStmt *s = lf_new(ctx, sizeof *s);
    s->kind = LF_SK_LABEL;
    s->first = fmt_symbol(ctx, &n->first, "::", shape);
    toks_push(ctx, &s->first.leading, indent_trivia(ctx, shape));
    s->name = format_token_ref(ctx, &n->name, shape);
    s->end_token = fmt_symbol(ctx, &n->end_token, "::", shape);
    toks_push(ctx, &s->end_token.trailing, newline_tok());
    return s;
}

static const LfStmt *format_stmt(const LfCtx *ctx, const LfStmt *st, LfShape shape) {
    if (should_format_node_skip(ctx, lead_trivia(LF_N_STMT, st))) return st;
    const LfFT lead = ft_append(toks1(ctx, indent_trivia(ctx, shape)));
    const LfFT trail = ft_append(one_newline(ctx));
    switch (st->kind) {
    case LF_SK_ASSIGNMENT:
        return upd_trivia(ctx, LF_N_STMT, format_assignment_no_trivia(ctx, st, shape), lead, trail);
    case LF_SK_LOCAL:
        return upd_trivia(ctx, LF_N_STMT, format_local_assignment_no_trivia(ctx, st, shape), lead, trail);
    case LF_SK_CALL: {
        LfStmt *s = lf_new(ctx, sizeof *s);
        s->kind = LF_SK_CALL;
        s->call = upd_trivia(ctx, LF_N_CALL, format_function_call(ctx, st->call, shape), lead, trail);
        return s;
    }
    case LF_SK_DO:
        return format_do_block(ctx, st, shape);
    case LF_SK_GENERIC_FOR:
        return format_generic_for(ctx, st, shape);
    case LF_SK_IF:
        return format_if(ctx, st, shape);
    case LF_SK_NUMERIC_FOR:
        return format_numeric_for(ctx, st, shape);
    case LF_SK_REPEAT:
        return format_repeat(ctx, st, shape);
    case LF_SK_WHILE:
        return format_while(ctx, st, shape);
    case LF_SK_FUNCTION_DECL:
        return format_function_declaration(ctx, st, shape);
    case LF_SK_LOCAL_FUNCTION:
        return format_local_function(ctx, st, shape);
    case LF_SK_GOTO:
        return format_goto(ctx, st, shape);
    case LF_SK_LABEL:
        return format_label(ctx, st, shape);
    }
    return st;
}

// ---- block.rs ----------------------------------------------------------------------

static bool is_function_or_table(const LfExpr *e) { return e->kind == LF_EK_TABLE || e->kind == LF_EK_FUNCTION; }

static LfLastStmt format_return(const LfCtx *ctx, const LfLastStmt *r, LfShape shape) {
    LfLastStmt out;
    memset(&out, 0, sizeof out);
    if (r->returns.len == 0) {
        out.token = fmt_symbol(ctx, &r->token, "return", shape);
        return out;
    }
    LfTokenRef token = fmt_symbol(ctx, &r->token, "return ", shape);
    shape = shape_add(shape, 7);
    const LfList *returns = &r->returns;
    const bool token_trailing_comments = has_trailing_comments(LF_N_TOKREF, &r->token, LF_CS_SINGLE);
    const bool contains = token_trailing_comments || punctuated_inline_comments(ctx, returns, LF_N_EXPR, true);
    bool all_function_or_table = true;
    for (size_t i = 0; i < returns->len; i++)
        all_function_or_table = all_function_or_table && is_function_or_table(returns->pairs[i].value);
    bool should_multiline = false;
    LfList singleline_returns = {NULL, 0, 0};
    if (contains) {
        should_multiline = true;
    } else if (all_function_or_table) {
        singleline_returns = format_punctuated(ctx, returns, LF_N_EXPR, shape, fmt_expr_fn);
    } else {
        singleline_returns = format_punctuated(ctx, returns, LF_N_EXPR, shape_infinite(shape), fmt_expr_fn);
        should_multiline = shape_over(shape_add(shape, lf_len(LF_N_LIST_EXPR, &singleline_returns, false, true)));
    }
    const bool comment_between =
        token_trailing_comments || has_leading_comments(LF_N_EXPR, returns->pairs[0].value, LF_CS_SINGLE);
    if (comment_between) {
        const LfTokenRef ret = fmt_symbol(ctx, &r->token, "return", shape);
        token = hang_equal_token(ctx, &ret, shape, false);
    }
    LfList formatted = {NULL, 0, 0};
    if (should_multiline) {
        if (returns->len > 1 || comment_between) {
            const size_t hang_level = all_function_or_table ? LF_NO_HANG : 1;
            const LfList multi = format_punctuated_multiline(ctx, returns, LF_N_EXPR, shape, fmt_expr_fn, hang_level);
            for (size_t idx = 0; idx < multi.len; idx++) {
                LfPair pr = multi.pairs[idx];
                const LfExpr *original = returns->pairs[idx].value;
                LfShape sh = shape;
                if (!(idx == 0 && !comment_between)) {
                    sh = shape_reset(shape);
                    if (hang_level != LF_NO_HANG) sh = shape_with_indent(sh, shape_add_indent_level(sh, hang_level).indent);
                }
                if (expr_has_inline_comments(pr.value) ||
                    shape_over(shape_take_first(sh, lf_node_lines(ctx, LF_N_EXPR, pr.value, true, false)))) {
                    const LfExpr *e = hang_expression(ctx, original, sh, 1);
                    if (idx != 0) e = prepend_newline_indent(ctx, LF_N_EXPR, e, sh);
                    pr.value = e;
                }
                if (comment_between && idx == 0) {
                    LfTokens comments;
                    const LfExpr *first = take_leading_comments(ctx, LF_N_EXPR, pr.value, &comments);
                    pr.value = upd_lead(ctx, LF_N_EXPR, first, ft_replace(indented_comments(ctx, comments, sh)));
                }
                list_push_pair(ctx, &formatted, &pr);
            }
        } else {
            const LfList hanging = hang_punctuated_list(ctx, returns, shape);
            const LfShape hanging_shape = shape_take_first(shape, lf_node_lines(ctx, LF_N_LIST_EXPR, &hanging, true, true));
            const LfList normal = format_punctuated(ctx, returns, LF_N_EXPR, shape, fmt_expr_fn);
            const LfShape normal_shape = shape_take_first(shape, lf_node_lines(ctx, LF_N_LIST_EXPR, &normal, false, true));
            formatted = shape_used(hanging_shape) < shape_used(normal_shape) ? hanging : normal;
        }
    } else {
        formatted = singleline_returns;
    }
    out.token = token;
    out.returns = formatted;
    return out;
}

static bool expr_ends_with_ident_or_parens(const LfExpr *e) {
    switch (e->kind) {
    case LF_EK_PAREN:
    case LF_EK_CALL:
    case LF_EK_VAR:
        return true;
    case LF_EK_BINARY:
    case LF_EK_UNARY:
        return expr_ends_with_ident_or_parens(e->rhs);
    default:
        return false;
    }
}

static bool stmt_ends_with_ident_or_parens(const LfStmt *s) {
    switch (s->kind) {
    case LF_SK_ASSIGNMENT:
    case LF_SK_LOCAL:
        return s->exprs.len && expr_ends_with_ident_or_parens(s->exprs.pairs[s->exprs.len - 1].value);
    case LF_SK_CALL:
        return true;
    case LF_SK_REPEAT:
        return expr_ends_with_ident_or_parens(s->cond);
    default:
        return false;
    }
}

static bool var_has_parens(const LfVar *v) { return !v->is_name && !v->expr->prefix.is_name; }

static bool requires_semicolon(const LfStmt *s, const LfStmt *next) {
    if (!stmt_ends_with_ident_or_parens(s) || !next) return false;
    if (next->kind == LF_SK_CALL) return !next->call->prefix.is_name;
    if (next->kind == LF_SK_ASSIGNMENT) return next->vars.len && var_has_parens(next->vars.pairs[0].value);
    return false;
}

static LfTokens remove_leading_newlines(LfTokens lead) {
    size_t k = 0;
    while (k < lead.len && trivia_is_newline(&lead.items[k])) k++;
    LfTokens r = {lead.len - k ? lead.items + k : NULL, lead.len - k};
    return r;
}

// The trivia after a statement's last token, without the final newline, then
// the semicolon's comments, then a newline.
static LfTokens semicolon_trivia(const LfCtx *ctx, LfTokens trailing, const LfTokenRef *semi) {
    LfTokBuf b = {NULL, 0, 0};
    if (trailing.len) trailing.len--;
    tb_append(ctx, &b, trailing);
    const LfTokens *parts[2] = {&semi->leading, &semi->trailing};
    for (size_t p = 0; p < 2; p++)
        for (size_t i = 0; i < parts[p]->len; i++)
            if (lf_token_is_comment(&parts[p]->items[i])) {
                tb_push(ctx, &b, lf_spaces(ctx, 1));
                tb_push(ctx, &b, parts[p]->items[i]);
            }
    tb_push(ctx, &b, newline_tok());
    return tb_done(&b);
}

static LfLastStmt format_last_stmt_no_trivia(const LfCtx *ctx, const LfLastStmt *s, LfShape shape) {
    if (s->is_break) {
        LfLastStmt r;
        memset(&r, 0, sizeof r);
        r.is_break = true;
        r.token = fmt_symbol(ctx, &s->token, "break", shape);
        return r;
    }
    return format_return(ctx, s, shape);
}

LfBlock format_block(const LfCtx *ctx_in, const LfBlock *block, LfShape shape_in) {
    lf_spend_work(ctx_in);
    LfCtx ctx = *ctx_in;
    LfBlock out;
    memset(&out, 0, sizeof out);
    bool remove_newlines = true;
    for (size_t i = 0; i < block->nstmts; i++) {
        const LfStmtSemi *ss = &block->stmts[i];
        ctx = check_toggle_formatting(&ctx, lead_trivia(LF_N_STMT, ss->stmt));
        const LfShape shape = shape_reset(shape_in);
        const LfStmt *stmt = format_stmt(&ctx, ss->stmt, shape);
        if (remove_newlines) {
            if (!should_format_node_skip(&ctx, lead_trivia(LF_N_STMT, stmt))) {
                const LfTokenRef *t = lf_first_tok(LF_N_STMT, stmt);
                if (t) stmt = upd_lead(&ctx, LF_N_STMT, stmt, ft_replace(remove_leading_newlines(t->leading)));
            }
            remove_newlines = false;
        }
        const LfStmt *next = i + 1 < block->nstmts ? block->stmts[i + 1].stmt : NULL;
        LfStmtSemi o;
        memset(&o, 0, sizeof o);
        if (requires_semicolon(stmt, next)) {
            LfTokens trivia;
            stmt = take_trailing_trivia(&ctx, LF_N_STMT, stmt, &trivia);
            LfTokenRef semi = ss->has_semi ? fmt_symbol(&ctx, &ss->semi, ";", shape) : lf_sym(&ctx, ";");
            toks_append(&ctx, &semi.trailing, trivia);
            o.has_semi = true;
            o.semi = semi;
        } else if (ss->has_semi) {
            stmt = upd_trail(&ctx, LF_N_STMT, stmt,
                             ft_replace(semicolon_trivia(&ctx, trail_trivia(LF_N_STMT, stmt), &ss->semi)));
        }
        o.stmt = stmt;
        if (out.nstmts == out.cap) {
            const size_t ncap = out.cap ? out.cap * 2 : 8;
            LfStmtSemi *n = arena_alloc(lf_arena(&ctx), xmul(ncap, sizeof *n));
            if (out.nstmts) memcpy(n, out.stmts, out.nstmts * sizeof *n);
            out.stmts = n;
            out.cap = ncap;
        }
        out.stmts[out.nstmts++] = o;
    }
    if (block->last) {
        const LfLastStmt *ls = &block->last->stmt;
        ctx = check_toggle_formatting(&ctx, lead_trivia(LF_N_LAST, ls));
        const LfShape shape = shape_reset(shape_in);
        LfLastStmt last;
        if (should_format_node_skip(&ctx, lead_trivia(LF_N_LAST, ls))) {
            last = *ls;
        } else {
            const LfLastStmt f = format_last_stmt_no_trivia(&ctx, ls, shape);
            last = *(const LfLastStmt *)upd_trivia(&ctx, LF_N_LAST, &f, ft_append(toks1(&ctx, indent_trivia(&ctx, shape))),
                                                  ft_append(one_newline(&ctx)));
            if (remove_newlines && !should_format_node_skip(&ctx, lead_trivia(LF_N_LAST, &last)))
                last.token.leading = remove_leading_newlines(last.token.leading);
        }
        if (block->last->has_semi)
            last = *(const LfLastStmt *)upd_trail(
                &ctx, LF_N_LAST, &last,
                ft_replace(semicolon_trivia(&ctx, trail_trivia(LF_N_LAST, &last), &block->last->semi)));
        LfLastPair *lp = lf_new(&ctx, sizeof *lp);
        lp->stmt = last;
        out.last = lp;
    }
    return out;
}

// ---- trivia_util.rs helpers -------------------------------------------------------------

bool expr_has_inline_comments(const LfExpr *e) {
    switch (e->kind) {
    case LF_EK_BINARY:
        return token_contains_comments(&e->tok) || contains_comments(LF_N_EXPR, e->lhs) ||
               expr_has_inline_comments(e->rhs);
    case LF_EK_UNARY:
        return token_contains_comments(&e->tok) || expr_has_inline_comments(e->rhs);
    case LF_EK_PAREN:
        return any_comment(e->contained.open.trailing, LF_CS_ALL) ||
               any_comment(e->contained.close.leading, LF_CS_ALL) || contains_comments(LF_N_EXPR, e->rhs);
    default:
        return false;
    }
}

bool can_hang_expression(const LfExpr *e) {
    switch (e->kind) {
    case LF_EK_PAREN:
    case LF_EK_BINARY:
        return true;
    case LF_EK_UNARY:
        return can_hang_expression(e->rhs);
    case LF_EK_CALL:
        return !e->call->prefix.is_name && can_hang_expression(e->call->prefix.expr);
    case LF_EK_VAR:
        return !e->var->is_name && !e->var->expr->prefix.is_name && can_hang_expression(e->var->expr->prefix.expr);
    default:
        return false;
    }
}

bool is_block_empty(const LfBlock *b) { return b->nstmts == 0 && !b->last; }

// ---- entry point -----------------------------------------------------------------------

typedef struct SvList {
    StrView *items;
    size_t len, cap;
} SvList;

static void sv_push(Arena *a, SvList *l, StrView v) {
    if (l->len == l->cap) {
        const size_t ncap = l->cap ? l->cap * 2 : 64;
        StrView *n = arena_alloc(a, xmul(ncap, sizeof *n));
        if (l->len) memcpy(n, l->items, l->len * sizeof *n);
        l->items = n;
        l->cap = ncap;
    }
    l->items[l->len++] = v;
}

static StrView arena_from(Arena *a, const Str *s) {
    char *p = arena_strndup(a, s->ptr ? s->ptr : "", s->len);
    return sv_make(p, s->len);
}

// The string's value with escapes resolved enough to compare across quote styles.
static StrView string_key(Arena *a, const LfToken *t) {
    Str out = STR_INIT;
    const StrView x = t->text;
    if (t->quote == '[') {
        str_push(&out, '[');
        for (size_t i = 0; i < x.len; i++)
            if (!(x.ptr[i] == '\r' && i + 1 < x.len && x.ptr[i + 1] == '\n')) str_push(&out, x.ptr[i]);
    } else {
        str_push(&out, 'q');
        static const char kKept[] = "abfnrtuvxz0123456789\\\n\r";
        for (size_t i = 0; i < x.len; i++) {
            const char c = x.ptr[i];
            if (c == '\\' && i + 1 < x.len) {
                const char n = x.ptr[i + 1];
                if (n == '"' || n == '\'' || n == '\0' || memchr(kKept, n, sizeof kKept - 1) == NULL) {
                    // (std::string_view::find(c) also finds nothing for '\0' in the set)
                    str_push(&out, n);
                    i++;
                    continue;
                }
                str_push(&out, c);
                str_push(&out, n);
                i++;
                continue;
            }
            str_push(&out, c);
        }
    }
    const StrView r = arena_from(a, &out);
    str_free(&out);
    return r;
}

// Non-trivia tokens with the changes StyLua is allowed to make taken out:
// parentheses (it drops redundant ones and adds call parentheses), separators
// (semicolons go, tables gain or lose a trailing comma),
// string quoting, and leading-dot numbers.
static bool signature(Arena *a, StrView src, SvList *out) {
    LfTokens toks;
    LfParseError err;
    if (!lf_lex(a, src, &toks, &err)) return false;
    for (size_t i = 0; i < toks.len; i++) {
        const LfToken *t = &toks.items[i];
        if (lf_token_is_trivia(t) || t->type == LF_TT_EOF) continue;
        if (t->type == LF_TT_SYMBOL && (sv_eq_cstr(t->text, "(") || sv_eq_cstr(t->text, ")") ||
                                        sv_eq_cstr(t->text, ";") || sv_eq_cstr(t->text, ",")))
            continue;
        if (t->type == LF_TT_STRING) {
            sv_push(a, out, string_key(a, t));
        } else if (t->type == LF_TT_NUMBER && t->text.len && t->text.ptr[0] == '.') {
            char *p = arena_alloc(a, t->text.len + 1);
            p[0] = '0';
            memcpy(p + 1, t->text.ptr, t->text.len);
            sv_push(a, out, sv_make(p, t->text.len + 1));
        } else {
            sv_push(a, out, t->text);
        }
    }
    return true;
}

// Every comment's text, in order (trailing whitespace trimmed: StyLua trims it).
static SvList comments_of(Arena *a, StrView src) {
    SvList out = {NULL, 0, 0};
    LfTokens toks;
    LfParseError err;
    if (!lf_lex(a, src, &toks, &err)) return out;
    for (size_t i = 0; i < toks.len; i++) {
        const LfToken *t = &toks.items[i];
        if (t->type == LF_TT_SINGLE_LINE_COMMENT) {
            StrView s = t->text;
            while (s.len && (s.ptr[s.len - 1] == ' ' || s.ptr[s.len - 1] == '\t' || s.ptr[s.len - 1] == '\r')) s.len--;
            sv_push(a, &out, s);
        } else if (t->type == LF_TT_MULTI_LINE_COMMENT) {
            char *p = arena_alloc(a, t->text.len + 1);
            size_t n = 0;
            for (size_t k = 0; k < t->text.len; k++)
                if (t->text.ptr[k] != '\r') p[n++] = t->text.ptr[k];
            sv_push(a, &out, sv_make(p, n));
        }
    }
    return out;
}

static bool sv_lists_equal(const SvList *a, const SvList *b) {
    if (a->len != b->len) return false;
    for (size_t i = 0; i < a->len; i++)
        if (!sv_eq(a->items[i], b->items[i])) return false;
    return true;
}

enum { kWorkPerByte = 100, kWorkBase = 200000 };

static bool run_format(LfState *st, const LfCtx *ctx, const LfAst *ast, LfAst *out) {
    if (setjmp(st->exhausted)) return false;
    const LfShape shape = shape_new(ctx);
    out->block = format_block(ctx, &ast->block, shape);
    out->eof = format_eof(ctx, &ast->eof, shape);
    return true;
}

void lua_format(StrView src, const LuaFormatOptions *opts, LuaFormatResult *r) {
    memset(r, 0, sizeof *r);
    r->text = str_from(src);
    LfState *st = xcalloc(1, sizeof *st);
    arena_init(&st->arena);
    LfAst ast;
    LfParseError err;
    if (!lf_parse(&st->arena, src, &ast, &err)) {
        r->ok = false;
        str_set(&r->error, err.message);
        r->error_line = err.line;
        goto done;
    }
    LfCtx ctx;
    memset(&ctx, 0, sizeof ctx);
    ctx.cfg.column_width = opts->width > 0 ? (size_t)opts->width : 120;
    ctx.cfg.indent_width = opts->indent > 0 ? (size_t)opts->indent : 4;
    ctx.cfg.tabs = opts->use_tabs;
    ctx.st = st;
    st->work_left = kWorkPerByte * src.len + kWorkBase;
    LfAst out;
    memset(&out, 0, sizeof out);
    if (!run_format(st, &ctx, &ast, &out)) {
        r->ok = false;
        str_set(&r->error, SV_LIT("too deeply nested to format"));
        goto done;
    }
    Str text = STR_INIT;
    lf_print_ast(&text, &out);
    // The trees are done with: each check below gets the arena to itself.
    arena_free(&st->arena);
    if (!opts->verify) {
        r->ok = true;
        str_free(&r->text);
        r->text = text;
        goto done;
    }
    // Self-check: the output must lex to the same program and keep every comment.
    SvList a = {NULL, 0, 0}, b = {NULL, 0, 0};
    const StrView tv = str_view(&text);
    if (!signature(&st->arena, src, &a) || !signature(&st->arena, tv, &b) || !sv_lists_equal(&a, &b)) {
        r->ok = false;
        str_set(&r->error, SV_LIT("internal error: formatting changed the program; left unformatted"));
        const size_t n = a.len < b.len ? a.len : b.len;
        for (size_t k = 0; k < n; k++)
            if (!sv_eq(a.items[k], b.items[k])) {
                str_append_cstr(&r->error, " (`");
                str_append(&r->error, a.items[k]);
                str_append_cstr(&r->error, "` became `");
                str_append(&r->error, b.items[k]);
                str_append_cstr(&r->error, "`)");
                break;
            }
        str_free(&text);
        goto done;
    }
    arena_free(&st->arena);
    const SvList ca = comments_of(&st->arena, src), cb = comments_of(&st->arena, tv);
    if (!sv_lists_equal(&ca, &cb)) {
        r->ok = false;
        str_set(&r->error, SV_LIT("internal error: formatting lost a comment; left unformatted"));
        str_free(&text);
        goto done;
    }
    arena_free(&st->arena);
    LfAst check;
    if (!lf_parse(&st->arena, tv, &check, &err)) {
        r->ok = false;
        str_set(&r->error, SV_LIT("internal error: formatted output does not parse; left unformatted"));
        str_free(&text);
        goto done;
    }
    r->ok = true;
    str_free(&r->text);
    r->text = text;
done:
    str_free(&st->scratch);
    arena_free(&st->arena);
    free(st);
}

void lua_format_result_free(LuaFormatResult *r) {
    str_free(&r->text);
    str_free(&r->error);
}
