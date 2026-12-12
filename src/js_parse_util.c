// The C plumbing under the acorn port (js_parse_parser.h): exceptions
// (jsp_throw / jsp_try / unwind handlers -- what C++'s throw, try/catch and
// destructors did), the depth guard, arena-backed temporaries, and the
// UTF-16 / WTF-8 helpers.

#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "js_parse_parser.h"

// ---------------------------------------------------------------- exceptions

void jsp_unwind_push(JsParser *p, JspUnwind *u, void (*fn)(JsParser *p, JspUnwind *self)) {
    u->fn = fn;
    u->prev = p->unwind_top;
    p->unwind_top = u;
}

void jsp_unwind_pop(JsParser *p, JspUnwind *u) {
    // Handlers are strictly nested: the one leaving is the innermost.
    if (p->unwind_top != u) abort();
    p->unwind_top = u->prev;
}

void jsp_throw(JsParser *p, int kind, const JspErr *e) {
    JspTry *t = p->try_top;
    if (!t) abort();  // every parse runs inside jsp_parseRecording's jsp_try
    JspErr copy = *e;  // `e` may live in a frame the handlers belong to
    // Destructors / catch-and-rethrow handlers, innermost first, as C++
    // unwinding runs them; each frame is still alive while its runs.
    while (p->unwind_top != t->unwind) {
        JspUnwind *u = p->unwind_top;
        p->unwind_top = u->prev;
        u->fn(p, u);
    }
    p->exc_kind = kind;
    p->exc = copy;
    longjmp(t->jb, 1);
}

void jsp_raise(JsParser *p, int pos, StrView message) {
    JspErr e;
    e.message = message;
    e.pos = pos;
    e.raisedAt = p->pos;
    jsp_throw(p, JSP_EXC_SYNTAX, &e);
}

void jsp_raisef(JsParser *p, int pos, const char *fmt, ...) {
    Str s = STR_INIT;
    va_list ap;
    va_start(ap, fmt);
    str_vappendf(&s, fmt, ap);
    va_end(ap);
    StrView m = jsp_tmp_str(p, str_view(&s));
    str_free(&s);
    jsp_raise(p, pos, m);
}

void jsp_unexpected(JsParser *p, int pos) { jsp_raise(p, pos >= 0 ? pos : p->start, SV_LIT("Unexpected token")); }

// The frame that calls setjmp: kept small, and everything it reads after
// the longjmp is either in `t` (not modified after setjmp) or re-read
// from the parser.
bool jsp_try(JsParser *p, int kinds, JspTryFn fn, void *ctx, JspErr *caught, int *caught_kind) {
    JspTry t;
    t.prev = p->try_top;
    t.unwind = p->unwind_top;
    t.snap_ctx_len = p->snap_ctx.len;
    t.snap_labels_len = p->snap_labels.len;
    t.snap_chars_len = p->snap_chars.len;
    p->try_top = &t;
    if (setjmp(t.jb) == 0) {
        fn(p, ctx);
        p->try_top = t.prev;
        return true;
    }
    p->try_top = t.prev;
    // The snapshots taken inside belong to frames that are gone.
    if (p->snap_ctx.len > t.snap_ctx_len) p->snap_ctx.len = t.snap_ctx_len;
    if (p->snap_labels.len > t.snap_labels_len) p->snap_labels.len = t.snap_labels_len;
    if (p->snap_chars.len > t.snap_chars_len) str_truncate(&p->snap_chars, t.snap_chars_len);
    if (!(p->exc_kind & kinds)) {
        JspErr e = p->exc;
        jsp_throw(p, p->exc_kind, &e);
    }
    if (caught) *caught = p->exc;
    if (caught_kind) *caught_kind = p->exc_kind;
    return false;
}

// ---------------------------------------------------------------- depth guard

static void depth_unwind(JsParser *p, JspUnwind *self) {
    (void)self;
    --p->depth;
}

void jsp_depth_enter(JsParser *p, JspDepthGuard *g) {
    if (++p->depth > p->maxDepth) {
        --p->depth;
        jsp_raise(p, p->start, SV_LIT("Too deeply nested"));
    }
    jsp_unwind_push(p, &g->u, depth_unwind);
}

void jsp_depth_leave(JsParser *p, JspDepthGuard *g) {
    jsp_unwind_pop(p, &g->u);
    --p->depth;
}

// ---------------------------------------------------------------- temporaries

void jsp_nvec_push(JsParser *p, JsNodeVec *v, JsNode *n) {
    if (v->len == v->cap) {
        size_t cap = v->cap ? v->cap * 2 : 8;
        JsNode **items = (JsNode **)arena_alloc(p->arena, xmul(cap, sizeof *items));
        if (v->len) memcpy(items, v->items, v->len * sizeof *items);
        v->items = items;
        v->cap = cap;
    }
    v->items[v->len++] = n;
}

JsNodeList jsp_list(JsParser *p, const JsNodeVec *v) {
    JsNodeList l;
    l.items = NULL;
    l.count = (uint32_t)v->len;
    if (v->len) {
        l.items = (JsNode **)arena_alloc(p->arena, xmul(v->len, sizeof *l.items));
        memcpy(l.items, v->items, v->len * sizeof *l.items);
    }
    return l;
}

void jsp_svvec_push(JsParser *p, JspSvVec *v, StrView s) {
    if (v->len == v->cap) {
        size_t cap = v->cap ? v->cap * 2 : 8;
        StrView *items = (StrView *)arena_alloc(&p->tmp, xmul(cap, sizeof *items));
        if (v->len) memcpy(items, v->items, v->len * sizeof *items);
        v->items = items;
        v->cap = cap;
    }
    v->items[v->len++] = s;
}

bool jsp_svvec_contains(const JspSvVec *v, StrView s) {
    for (size_t i = 0; i < v->len; i++)
        if (sv_eq(v->items[i], s)) return true;
    return false;
}

StrView jsp_str(JsParser *p, StrView s) {
    if (s.len == 0) return sv_make(NULL, 0);
    char *c = (char *)arena_alloc(p->arena, s.len);
    memcpy(c, s.ptr, s.len);
    return sv_make(c, s.len);
}

StrView jsp_tmp_str(JsParser *p, StrView s) {
    if (s.len == 0) return sv_make("", 0);
    char *c = (char *)arena_alloc(&p->tmp, s.len);
    memcpy(c, s.ptr, s.len);
    return sv_make(c, s.len);
}

StrView jsp_cat(JsParser *p, int n, ...) {
    va_list ap;
    size_t total = 0;
    va_start(ap, n);
    for (int i = 0; i < n; i++) total += va_arg(ap, StrView).len;
    va_end(ap);
    if (total == 0) return sv_make("", 0);
    char *c = (char *)arena_alloc(&p->tmp, total);
    size_t at = 0;
    va_start(ap, n);
    for (int i = 0; i < n; i++) {
        StrView s = va_arg(ap, StrView);
        if (s.len) memcpy(c + at, s.ptr, s.len);
        at += s.len;
    }
    va_end(ap);
    return sv_make(c, total);
}

StrView jsp_tmp_printf(JsParser *p, const char *fmt, ...) {
    Str s = STR_INIT;
    va_list ap;
    va_start(ap, fmt);
    str_vappendf(&s, fmt, ap);
    va_end(ap);
    StrView r = jsp_tmp_str(p, str_view(&s));
    str_free(&s);
    return r;
}

JspU16View jsp_slice(const JsParser *p, int a, int b) {
    if (a < 0) a = 0;
    if (a > p->inputLen) a = p->inputLen;
    if (b < 0) b = 0;
    if (b > p->inputLen) b = p->inputLen;
    JspU16View v;
    v.ptr = p->input + (b <= a ? 0 : a);
    v.len = b <= a ? 0 : (size_t)(b - a);
    return v;
}

StrView jsp_sliceStr(JsParser *p, int a, int b) {
    Str s = STR_INIT;
    jsp_to_wtf8(&s, jsp_slice(p, a, b));
    StrView r = jsp_tmp_str(p, str_view(&s));
    str_free(&s);
    return r;
}

// ---------------------------------------------------------------- UTF-16 / WTF-8

void jsp_u16_push(JspU16Buf *b, uint16_t c) {
    if (b->len == b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 32;
        b->items = (uint16_t *)xrealloc(b->items, xmul(cap, sizeof *b->items));
        b->cap = cap;
    }
    b->items[b->len++] = c;
}

void jsp_u16_append(JspU16Buf *b, JspU16View v) {
    for (size_t i = 0; i < v.len; i++) jsp_u16_push(b, v.ptr[i]);
}

JspU16View jsp_u16_view(const JspU16Buf *b) {
    JspU16View v;
    v.ptr = b->items;
    v.len = b->len;
    return v;
}

bool jsp_u16_eq_ascii(JspU16View v, const char *ascii) {
    size_t n = strlen(ascii);
    if (v.len != n) return false;
    for (size_t i = 0; i < n; i++)
        if (v.ptr[i] != (uint16_t)(unsigned char)ascii[i]) return false;
    return true;
}

void jsp_append_wtf8(Str *out, uint32_t cp) {
    if (cp < 0x80) {
        str_push(out, (char)cp);
    } else if (cp < 0x800) {
        str_push(out, (char)(0xC0 | (cp >> 6)));
        str_push(out, (char)(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        str_push(out, (char)(0xE0 | (cp >> 12)));
        str_push(out, (char)(0x80 | ((cp >> 6) & 0x3F)));
        str_push(out, (char)(0x80 | (cp & 0x3F)));
    } else {
        str_push(out, (char)(0xF0 | (cp >> 18)));
        str_push(out, (char)(0x80 | ((cp >> 12) & 0x3F)));
        str_push(out, (char)(0x80 | ((cp >> 6) & 0x3F)));
        str_push(out, (char)(0x80 | (cp & 0x3F)));
    }
}

void jsp_to_wtf8(Str *out, JspU16View s) {
    str_reserve(out, out->len + s.len);
    for (size_t i = 0; i < s.len; ++i) {
        uint32_t c = s.ptr[i];
        if (c >= 0xD800 && c <= 0xDBFF && i + 1 < s.len && s.ptr[i + 1] >= 0xDC00 && s.ptr[i + 1] <= 0xDFFF) {
            c = 0x10000 + ((c - 0xD800) << 10) + ((uint32_t)s.ptr[i + 1] - 0xDC00);
            ++i;
        }
        jsp_append_wtf8(out, c);
    }
}

bool jsp_has_lone_surrogate(StrView s) {
    for (size_t i = 0; i + 1 < s.len; ++i) {
        if ((unsigned char)s.ptr[i] == 0xED && ((unsigned char)s.ptr[i + 1] & 0xE0) == 0xA0) return true;
    }
    return false;
}
