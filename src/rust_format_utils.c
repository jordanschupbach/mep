// rust_format_utils.c -- rustfmt's utils.rs, shape.rs, spanned.rs,
// source_map.rs and skip.rs, plus the Rust `str` helpers the port leans on,
// and the C port's infrastructure: the per-call session (arena, panic catch
// frames), RfBuf and the arena string helpers.
// Ported from rustfmt (rust-lang/rust 1.97.1 src/tools/rustfmt, MIT OR Apache-2.0).
// See rust_format_internal.h for the conventions.
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/tls.h"
#include "rust_format_internal.h"
#include "rust_format_comment_scan.h"
#include "rust_format_shape.h"
#include "rust_format_spelling.h"
#include "rust_format_text.h"

// ---------------------------------------------------------------------------
// Session.

MEP_TLS_DEFINE(static, RfSession *, rf_current)
#ifdef __TINYC__
#define RF_CURRENT (*rf_current_slot())
#else
#define RF_CURRENT rf_current
#endif

void rf_session_begin(RfSession *s) {
    arena_init(&s->arena);
    s->catch_top = NULL;
    s->panic_msg = "";
    s->panic_pos = 0;
    s->owned_parses.items = NULL;
    s->owned_parses.len = 0;
    s->owned_parses.cap = 0;
    s->prev = RF_CURRENT;
    RF_CURRENT = s;
}

void rf_session_end(RfSession *s) {
    for (size_t i = 0; i < s->owned_parses.len; i++) rust_parse_free(s->owned_parses.items[i]);
    arena_free(&s->arena);
    RF_CURRENT = s->prev;
}

RfSession *rf_session(void) {
    RfSession *s = RF_CURRENT;
    if (!s) {
        fputs("rust_format: no active formatter session\n", stderr);
        abort();
    }
    return s;
}

Arena *rf_arena(void) { return &rf_session()->arena; }

void rf_session_own_parse(ParseResult *pr) {
    RfSession *s = rf_session();
    arena_push(&s->arena, &s->owned_parses, pr);
}

// ---------------------------------------------------------------------------
// Panics, depth cap, work budget.

_Noreturn void rf_panic(const char *msg, uint32_t pos) {
    RfSession *s = RF_CURRENT;
    if (!s || !s->catch_top) {
        fprintf(stderr, "rust_format: uncaught formatter panic: %s\n", msg ? msg : "");
        abort();
    }
    s->panic_msg = msg ? msg : "";
    s->panic_pos = pos;
    RfCatch *c = s->catch_top;
    s->catch_top = c->prev;
    longjmp(c->jb, 1);
}

// The printf-formatted text, kept in the session's arena and NUL-terminated.
MEP_PRINTF(1, 0)
static StrView rf_vfmt(const char *fmt, va_list ap) {
    Str text = STR_INIT;
    str_vappendf(&text, fmt, ap);
    const StrView kept = sv_make(arena_strndup(rf_arena(), text.len ? text.ptr : "", text.len), text.len);
    str_free(&text);
    return kept;
}

_Noreturn void rf_panicf(uint32_t pos, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    const StrView text = rf_vfmt(fmt, ap);
    va_end(ap);
    rf_panic(text.ptr, pos);
}

_Noreturn void rf_repanic(void) {
    RfSession *s = rf_session();
    rf_panic(s->panic_msg, s->panic_pos);
}

void rf_catch_enter(RfCatch *c) {
    RfSession *s = rf_session();
    c->prev = s->catch_top;
    s->catch_top = c;
}

void rf_catch_leave(RfCatch *c) {
    RfSession *s = rf_session();
    if (s->catch_top != c) {
        fputs("rust_format: catch frames left out of order\n", stderr);
        abort();
    }
    s->catch_top = c->prev;
}

const char *rf_panic_message(void) { return rf_session()->panic_msg; }
uint32_t rf_panic_pos(void) { return rf_session()->panic_pos; }

void rf_depth_enter(RfFormatState *st) {
    st->depth++;
    if (st->depth > st->max_depth) {
        st->depth--;
        rf_panic(RF_PANIC_TOO_DEEP, 0);
    }
    if (st->work_budget != 0 && ++st->work > st->work_budget) {
        st->depth--;
        rf_panic(RF_PANIC_WORK_BUDGET, 0);
    }
}

// ---------------------------------------------------------------------------
// Arena strings.

void rf_buf_reserve(RfBuf *b, size_t cap) {
    if (b->ptr && cap <= b->cap) return;
    size_t ncap = b->cap ? b->cap * 2 : 16;
    if (ncap < cap) ncap = cap;
    char *p = arena_alloc(rf_arena(), ncap + 1);
    if (b->len) memcpy(p, b->ptr, b->len);
    p[b->len] = '\0';
    b->ptr = p;
    b->cap = ncap;
}

void rf_buf_push(RfBuf *b, StrView s) {
    rf_buf_reserve(b, b->len + s.len);
    if (s.len) memcpy(b->ptr + b->len, s.ptr, s.len);
    b->len += s.len;
    b->ptr[b->len] = '\0';
}

void rf_buf_push_cstr(RfBuf *b, const char *s) { rf_buf_push(b, sv_from_cstr(s)); }

void rf_buf_push_char(RfBuf *b, char c) {
    rf_buf_reserve(b, b->len + 1);
    b->ptr[b->len++] = c;
    b->ptr[b->len] = '\0';
}

void rf_buf_pushf(RfBuf *b, const char *fmt, ...) {
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    size_t len = n > 0 ? (size_t)n : 0;
    rf_buf_reserve(b, b->len + len);
    vsnprintf(b->ptr + b->len, len + 1, fmt, ap2);
    va_end(ap2);
    b->len += len;
    b->ptr[b->len] = '\0';
}

void rf_buf_truncate(RfBuf *b, size_t len) {
    if (len >= b->len) return;
    b->len = len;
    b->ptr[len] = '\0';
}

RfBuf rf_buf_from(StrView s) {
    RfBuf b = RF_BUF_INIT;
    rf_buf_reserve(&b, s.len);
    rf_buf_push(&b, s);
    return b;
}

StrView rf_keep(StrView s) {
    char *p = arena_strndup(rf_arena(), s.ptr ? s.ptr : "", s.len);
    return sv_make(p, s.len);
}

StrView rf_concat(StrView a, StrView b) { return rf_concat4(a, b, sv_make("", 0), sv_make("", 0)); }
StrView rf_concat3(StrView a, StrView b, StrView c) { return rf_concat4(a, b, c, sv_make("", 0)); }

StrView rf_concat4(StrView a, StrView b, StrView c, StrView d) {
    size_t len = a.len + b.len + c.len + d.len;
    char *p = arena_alloc(rf_arena(), len + 1);
    size_t at = 0;
    const StrView parts[4] = {a, b, c, d};
    for (size_t i = 0; i < 4; i++) {
        if (parts[i].len) memcpy(p + at, parts[i].ptr, parts[i].len);
        at += parts[i].len;
    }
    p[len] = '\0';
    return sv_make(p, len);
}

StrView rf_fmt(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    const StrView text = rf_vfmt(fmt, ap);
    va_end(ap);
    return text;
}

StrView rf_take_str(Str *s) {
    StrView v = rf_keep(str_view(s));
    str_free(s);
    return v;
}

const char *rf_cstr(StrView s) { return rf_keep(s).ptr; }

// ---------------------------------------------------------------------------
// String helpers.

StrView rf_trim_start(StrView s) {
    StrView trimmed = rust_format_trim_start(s);
    return sv_tail(s, s.len - trimmed.len);
}

StrView rf_trim_end(StrView s) {
    StrView trimmed = rust_format_trim_end(s);
    return sv_sub(s, 0, trimmed.len);
}

StrView rf_trim(StrView s) { return rf_trim_end(rf_trim_start(s)); }
bool rf_starts_with(StrView s, StrView p) { return sv_starts_with(s, p); }
bool rf_ends_with(StrView s, StrView p) { return sv_ends_with(s, p); }
bool rf_contains(StrView s, StrView p) { return sv_find(s, p, 0) != SV_NPOS; }
bool rf_contains_char(StrView s, char c) { return sv_find_char(s, c, 0) != SV_NPOS; }

StrViewVec rf_lines(StrView s) {
    StrViewVec out = {NULL, 0, 0};
    StrView remaining = s;
    StrView line;
    while (rust_format_next_line(&remaining, &line)) rf_push(&out, line);
    return out;
}

StrView rf_join(const StrViewVec *parts, StrView sep) {
    RfBuf out = RF_BUF_INIT;
    for (size_t i = 0; i < parts->len; i++) {
        if (i) rf_buf_push(&out, sep);
        rf_buf_push(&out, parts->items[i]);
    }
    return rf_buf_view(&out);
}

StrView rf_repeat(StrView s, size_t n) {
    RfBuf out = RF_BUF_INIT;
    rf_buf_reserve(&out, s.len * n);
    for (size_t i = 0; i < n; i++) rf_buf_push(&out, s);
    return rf_buf_view(&out);
}

size_t rf_unicode_str_width(StrView s) { return rust_format_display_width(s); }

// ---------------------------------------------------------------------------
// config

size_t rf_config_scaled(const RfConfig *c, size_t v) {
    if (c->max_width_ <= 100) return v;
    float ratio = roundf((float)c->max_width_ / 100.0f * 10.0f) / 10.0f;
    return (size_t)lroundf((float)v * ratio);
}

// ---------------------------------------------------------------------------
// shape.rs

static RustFormatIndent c_indent(RfIndent indent) {
    RustFormatIndent i = {indent.block_indent, indent.alignment};
    return i;
}
static RfIndent rf_indent_of(RustFormatIndent indent) { return rf_indent_new(indent.block, indent.alignment); }
static RustFormatShape c_shape(RfShape shape) {
    RustFormatShape s = {shape.width, c_indent(shape.indent), shape.offset};
    return s;
}
static RfShape rf_shape_of(RustFormatShape shape) {
    RfShape s = {shape.width, rf_indent_of(shape.indent), shape.offset};
    return s;
}

RfIndent rf_indent_from_width(const RfConfig *config, size_t width) {
    (void)config;
    return rf_indent_new(width, 0);
}

RfIndent rf_indent_block_indent(RfIndent i, const RfConfig *config) {
    return rf_indent_of(rust_format_block_indent(c_indent(i), rf_config_tab_spaces(config)));
}

RfIndent rf_indent_block_unindent(RfIndent i, const RfConfig *config) {
    return rf_indent_of(rust_format_block_unindent(c_indent(i), rf_config_tab_spaces(config)));
}

StrView rf_indent_to_string_inner(RfIndent i, const RfConfig *config, size_t offset) {
    (void)config;
    RustFormatIndent indent = c_indent(i);
    bool newline = offset == 0;
    size_t len = rust_format_indent_text(indent, newline, NULL);
    char *p = arena_alloc(rf_arena(), len + 1);
    rust_format_indent_text(indent, newline, p);
    p[len] = '\0';
    return sv_make(p, len);
}

StrView rf_indent_to_string(RfIndent i, const RfConfig *config) { return rf_indent_to_string_inner(i, config, 1); }
StrView rf_indent_to_string_with_newline(RfIndent i, const RfConfig *config) {
    return rf_indent_to_string_inner(i, config, 0);
}

RfShape rf_shape_visual_indent(RfShape s, size_t delta) {
    return rf_shape_of(rust_format_visual_shape(c_shape(s), delta));
}

RfShape rf_shape_block_indent(RfShape s, size_t delta) {
    return rf_shape_of(rust_format_block_shape(c_shape(s), delta));
}

RfShape rf_shape_comment(RfShape s, const RfConfig *config) {
    return rf_shape_of(rust_format_comment_shape(c_shape(s), rf_config_comment_width(config)));
}

RfOptShape rf_shape_sub_width(RfShape s, size_t delta) {
    RustFormatShape shape = c_shape(s);
    if (!rust_format_sub_shape(&shape, delta, false)) return rf_none_shape();
    return rf_some_shape(rf_shape_of(shape));
}

RfOptShape rf_shape_shrink_left(RfShape s, size_t delta) {
    RustFormatShape shape = c_shape(s);
    if (!rust_format_sub_shape(&shape, delta, true)) return rf_none_shape();
    return rf_some_shape(rf_shape_of(shape));
}

StrView rf_shape_to_string_with_newline(RfShape s, const RfConfig *config) {
    RfIndent offset_indent = s.indent;
    offset_indent.alignment = s.offset;
    return rf_indent_to_string_inner(offset_indent, config, 0);
}

// ---------------------------------------------------------------------------
// rewrite.rs / visitor.rs SnippetProvider / source_map.rs

void rf_ctx_init(RfCtx *ctx, ParseResult *pr, const RfConfig *config, const RfSnippetProvider *sp,
                 RfFormatState *state) {
    memset(ctx, 0, sizeof *ctx);
    ctx->pr = pr;
    ctx->config = config;
    ctx->snippet_provider = sp;
    ctx->state = state;
    ctx->inside_macro = RF_NEW(bool);
    ctx->skipped_range = RF_NEW(RfRangeVec);
}

StrView rf_ctx_snippet(const RfCtx *ctx, Span span) {
    RfOpt s = rf_sp_span_to_snippet(ctx->snippet_provider, span);
    if (!s.has) rf_panic("bad span", span.lo);
    return s.v;
}

static size_t search_span(StrView source, StrView needle) {
    RfOptSize found = rf_find_uncommented(source, needle);
    return found.has ? found.v : SV_NPOS;
}

static RfOptU32 source_position(StrView snippet, StrView needle, uint32_t base, bool last, bool after) {
    RfOptU32 r = {false, 0};
    size_t offset;
    if (!rust_format_source_offset(snippet, needle, last, after, search_span, &offset)) return r;
    r.has = true;
    r.v = base + (uint32_t)offset;
    return r;
}

RfOptU32 rf_sp_opt_span_before(const RfSnippetProvider *sp, Span original, StrView needle) {
    RfOpt snippet = rf_sp_span_to_snippet(sp, original);
    if (!snippet.has) {
        RfOptU32 none = {false, 0};
        return none;
    }
    return source_position(snippet.v, needle, original.lo, false, false);
}

RfOptU32 rf_sp_opt_span_after(const RfSnippetProvider *sp, Span original, StrView needle) {
    RfOpt snippet = rf_sp_span_to_snippet(sp, original);
    if (!snippet.has) {
        RfOptU32 none = {false, 0};
        return none;
    }
    return source_position(snippet.v, needle, original.lo, false, true);
}

uint32_t rf_sp_span_after(const RfSnippetProvider *sp, Span original, StrView needle) {
    RfOptU32 pos = rf_sp_opt_span_after(sp, original, needle);
    if (!pos.has) rf_panicf(original.lo, "bad span: `" RF_SV_FMT "`", RF_SV_ARG(needle));
    return pos.v;
}

uint32_t rf_sp_span_before(const RfSnippetProvider *sp, Span original, StrView needle) {
    RfOptU32 pos = rf_sp_opt_span_before(sp, original, needle);
    if (!pos.has) rf_panicf(original.lo, "bad span: `" RF_SV_FMT "`", RF_SV_ARG(needle));
    return pos.v;
}

uint32_t rf_sp_span_after_last(const RfSnippetProvider *sp, Span original, StrView needle) {
    RfOpt snippet = rf_sp_span_to_snippet(sp, original);
    if (!snippet.has) rf_panic("bad span", original.lo);
    return source_position(snippet.v, needle, original.lo, true, true).v;  // the `last` search always succeeds
}

uint32_t rf_sp_span_before_last(const RfSnippetProvider *sp, Span original, StrView needle) {
    RfOpt snippet = rf_sp_span_to_snippet(sp, original);
    if (!snippet.has) rf_panic("bad span", original.lo);
    return source_position(snippet.v, needle, original.lo, true, false).v;
}

// ---------------------------------------------------------------------------
// skip.rs

static bool skip_names_contains(const StrViewVec *values, StrView name) {
    for (size_t i = 0; i < values->len; i++) {
        if (sv_eq(values->items[i], name)) return true;
    }
    return false;
}

// A fresh array holding `base` plus the names of `add` not yet in it (set
// insert); never grows a buffer another copy may share.
static StrViewVec skip_names_union(const StrViewVec *base, const StrView *add, size_t n) {
    StrViewVec out = {NULL, 0, 0};
    for (size_t i = 0; i < base->len; i++) rf_push(&out, base->items[i]);
    for (size_t i = 0; i < n; i++) {
        if (!skip_names_contains(&out, add[i])) rf_push(&out, add[i]);
    }
    return out;
}

void rf_skip_names_extend(RfSkipNameContext *s, const StrViewVec *names) {
    if (!s->all) s->values = skip_names_union(&s->values, names->items, names->len);
}

void rf_skip_names_update(RfSkipNameContext *s, const RfSkipNameContext *other) {
    switch (rust_format_merge_skip_names(s->all, other->all)) {
    case RUST_FORMAT_SKIP_SET_ALL:
        rf_skip_names_skip_all(s);
        break;
    case RUST_FORMAT_SKIP_MERGE_NAMES:
        if (s != other) s->values = skip_names_union(&s->values, other->values.items, other->values.len);
        break;
    default:
        break;
    }
}

bool rf_skip_names_skip(const RfSkipNameContext *s, StrView name) {
    return s->all || skip_names_contains(&s->values, name);
}

void rf_skip_names_skip_all(RfSkipNameContext *s) {
    s->all = true;
    s->values.items = NULL;
    s->values.len = 0;
    s->values.cap = 0;
}

void rf_skip_ctx_update(RfSkipContext *s, const RfSkipContext *other) {
    rf_skip_names_update(&s->macros, &other->macros);
    rf_skip_names_update(&s->attributes, &other->attributes);
}

static uint8_t skip_attribute(const PathSegmentVec *segments) {
    if (segments->len < 2 || segments->len > 3) return RUST_FORMAT_SKIP_NONE;
    const PathSegment *third = segments->len == 3 ? &segments->items[2] : NULL;
    return rust_format_skip_attribute(segments->len, segments->items[0].ident.name, segments->items[1].ident.name,
                                      third ? third->ident.name : sv_make(NULL, 0), third && third->args);
}

typedef struct {
    const ParseResult *parsed;
    StrViewVec names;
} SkipNamesEnv;

static uint8_t skip_token_kind(void *data, size_t index) {
    const SkipNamesEnv *env = data;
    switch (env->parsed->tokens.items[index].kind) {
    case RUST_TOK_Ident: return RUST_FORMAT_SKIP_IDENT;
    case RUST_TOK_PathSep: return RUST_FORMAT_SKIP_PATH_SEP;
    case RUST_TOK_Literal: return RUST_FORMAT_SKIP_LITERAL;
    case RUST_TOK_Comma: return RUST_FORMAT_SKIP_COMMA;
    default: return RUST_FORMAT_SKIP_OTHER;
    }
}

static void skip_token_add(void *data, size_t index) {
    SkipNamesEnv *env = data;
    const Token *token = &env->parsed->tokens.items[index];
    StrView name = token->raw ? rf_concat(SV_LIT("r#"), token->sym) : rf_keep(token->sym);
    rf_push(&env->names, name);
}

void rf_skip_ctx_update_with_attrs(RfSkipContext *s, const ParseResult *pr, const AttrVec *attrs) {
    for (size_t i = 0; i < attrs->len; i++) {
        const Attribute *attr = &attrs->items[i];
        if (attr->is_doc_comment || !attr->path || attr->args.kind != AttrArgs_Delimited ||
            attr->args.delim.delim != DelimKind_Paren)
            continue;
        uint8_t category = skip_attribute(&attr->path->segments);
        if (category != RUST_FORMAT_SKIP_MACROS && category != RUST_FORMAT_SKIP_ATTRIBUTES) continue;
        RfSkipNameContext *target = category == RUST_FORMAT_SKIP_MACROS ? &s->macros : &s->attributes;
        if (target->all) continue;

        SkipNamesEnv env = {pr, {NULL, 0, 0}};
        bool valid = rust_format_skip_names(attr->args.delim.tok_lo, attr->args.delim.tok_hi, skip_token_kind,
                                            skip_token_add, &env);
        if (valid) rf_skip_names_extend(target, &env.names);
    }
}

bool rf_is_skip_attr(const PathSegmentVec *segments) { return skip_attribute(segments) != RUST_FORMAT_SKIP_NONE; }

// ---------------------------------------------------------------------------
// spanned.rs

static bool outer_attr_lo(const void *data, size_t index, uint32_t *offset) {
    const AttrVec *attrs = data;
    const Attribute *attr = &attrs->items[index];
    *offset = attr->span.lo;
    return attr->style == AttrStyle_Outer;
}

static Span with_attrs_lo_hi(const AttrVec *attrs, uint32_t lo, uint32_t hi) {
    uint32_t start = rust_format_outer_attr_start(lo, attrs->len, outer_attr_lo, attrs);
    return rf_mk_sp(start, hi);
}

Span rf_spanned_item(const Item *x) { return with_attrs_lo_hi(&x->attrs, x->span.lo, x->span.hi); }
Span rf_spanned_expr(const Expr *x) { return with_attrs_lo_hi(&x->attrs, x->span.lo, x->span.hi); }
Span rf_spanned_expr_field(const ExprField *x) { return with_attrs_lo_hi(&x->attrs, x->span.lo, x->span.hi); }
Span rf_spanned_local(const Local *x) { return with_attrs_lo_hi(&x->attrs, x->span.lo, x->span.hi); }
Span rf_spanned_where_predicate(const WherePredicate *x) {
    return with_attrs_lo_hi(&x->attrs, x->span.lo, x->span.hi);
}

static bool stmt_start(const void *opaque, uint8_t kind, uint32_t *lo) {
    const Stmt *stmt = opaque;
    switch (kind) {
    case RUST_AST_STMT_Let: *lo = rf_spanned_local(stmt->local).lo; return true;
    case RUST_AST_STMT_Item: *lo = rf_spanned_item(stmt->item).lo; return true;
    case RUST_AST_STMT_Expr:
    case RUST_AST_STMT_Semi: *lo = rf_spanned_expr(stmt->expr).lo; return true;
    case RUST_AST_STMT_MacCall:
        if (stmt->mac->attrs.len == 0) return false;
        *lo = stmt->mac->attrs.items[0].span.lo;
        return true;
    default:
        return false;
    }
}

Span rf_spanned_stmt(const Stmt *x) {
    RustFormatSourceRange original = {x->span.lo, x->span.hi};
    RustFormatSourceRange range = rust_format_stmt_range(original, x->kind, stmt_start, x);
    Span s = {range.lo, range.hi};
    return s;
}

Span rf_spanned_pat(const Pat *x) { return x->span; }
Span rf_spanned_ty(const Ty *x) { return x->span; }

Span rf_spanned_arm(const Arm *x) {
    uint32_t lo = x->attrs.len == 0 ? x->pat->span.lo : x->attrs.items[0].span.lo;
    uint32_t hi = x->body ? x->body->span.hi : x->pat->span.hi;
    return with_attrs_lo_hi(&x->attrs, lo, hi);
}

Span rf_spanned_param(const Param *x) {
    if (rf_is_named_param(x)) return rf_mk_sp(rf_span_lo_for_param(x), x->ty->span.hi);
    return x->ty->span;
}

Span rf_spanned_generic_param(const GenericParam *x) {
    const uint32_t *attribute_lo = x->attrs.len == 0 ? NULL : &x->attrs.items[0].span.lo;
    const uint32_t *const_lo = x->kind == GenericParam_Const ? &x->const_span.lo : NULL;
    Span bound = {0, 0};
    if (x->bounds.len) bound = generic_bound_span(&x->bounds.items[x->bounds.len - 1]);
    const Ty *type = x->kind == GenericParam_Type    ? x->default_ty
                     : x->kind == GenericParam_Const ? x->const_ty
                                                     : NULL;
    Span type_span = {0, 0};
    if (type) type_span = rf_spanned_ty(type);
    RustFormatSourceRange ident = {x->ident.span.lo, x->ident.span.hi};
    RustFormatSourceRange range = rust_format_generic_param_range(
        ident, attribute_lo, const_lo, x->bounds.len == 0 ? NULL : &bound.hi, type ? &type_span.hi : NULL);
    Span s = {range.lo, range.hi};
    return s;
}

Span rf_spanned_field_def(const FieldDef *x) { return with_attrs_lo_hi(&x->attrs, x->span.lo, x->ty->span.hi); }

Span rf_spanned_fn_ret_ty(const FnRetTy *x) { return x->ty ? x->ty->span : x->span; }

Span rf_spanned_generic_arg(const GenericArg *x) {
    switch (x->kind) {
    case GenericArg_Lifetime: return x->lifetime.ident.span;
    case GenericArg_Type: return rf_spanned_ty(x->ty);
    case GenericArg_Const: return rf_spanned_expr(x->konst.value);
    default: break;
    }
    Span none = {0, 0};
    return none;
}

Span rf_spanned_generic_bound(const GenericBound *x) { return generic_bound_span(x); }

Span rf_spanned_precise_capturing_arg(const PreciseCapturingArg *x) {
    return x->is_lifetime ? x->lifetime.ident.span : x->path->span;
}

// ---------------------------------------------------------------------------
// utils.rs

StrView rf_rewrite_ident(const RfCtx *ctx, const Ident *ident) { return rf_ctx_snippet(ctx, ident->span); }

size_t rf_extra_offset(StrView text, RfShape shape) {
    return rust_format_extra_offset(text, rf_shape_used_width(shape));
}

static bool is_root_name(StrView name) { return sv_eq(name, SV_LIT("{{root}}")); }

bool rf_path_is_global(const Path *path) {
    return path && path->segments.len != 0 && is_root_name(path->segments.items[0].ident.name);
}

static RustFormatPathSegment path_segment_at(const void *opaque, size_t index) {
    const RustFormatPathSegment *segments = opaque;
    return segments[index];
}

// The segments' texts are computed up front (in order, as the C++ callback
// was called), so nothing that can panic runs while the heap Str is live.
static StrView spell_path(const RfCtx *ctx, const Path *path, bool source) {
    size_t n = path->segments.len;
    RustFormatPathSegment *segments = arena_calloc(rf_arena(), n ? n : 1, sizeof *segments);
    for (size_t index = 0; index < n; index++) {
        const PathSegment *seg = &path->segments.items[index];
        bool root = is_root_name(seg->ident.name);
        RustFormatPathSegment s;
        s.name = seg->ident.name;
        s.source = source && !(index == 0 && root) ? rf_rewrite_ident(ctx, &seg->ident) : sv_make(NULL, 0);
        s.arguments = !source && !root && seg->args ? rf_ctx_snippet(ctx, seg->args->span) : sv_make(NULL, 0);
        s.raw = seg->ident.raw;
        segments[index] = s;
    }
    Str out = STR_INIT;
    rust_format_path_spell(&out, n, path_segment_at, segments, source);
    return rf_take_str(&out);
}

StrView rf_path_to_string(const RfCtx *ctx, const Path *path) { return spell_path(ctx, path, false); }

bool rf_is_same_visibility(const RfCtx *ctx, const Visibility *a, const Visibility *b) {
    if (a->kind == Visibility_Restricted && b->kind == Visibility_Restricted)
        return sv_eq(rf_path_to_string(ctx, a->path), rf_path_to_string(ctx, b->path));
    return (a->kind == Visibility_Public && b->kind == Visibility_Public) ||
           (a->kind == Visibility_Inherited && b->kind == Visibility_Inherited);
}

StrView rf_format_visibility(const RfCtx *ctx, const Visibility *vis) {
    Str out = STR_INIT;
    switch (vis->kind) {
    case Visibility_Public:
        rust_format_visibility_spell(&out, RUST_FORMAT_VIS_PUBLIC, sv_make(NULL, 0));
        break;
    case Visibility_Restricted: {
        StrView path = spell_path(ctx, vis->path, true);
        rust_format_visibility_spell(&out, RUST_FORMAT_VIS_RESTRICTED, path);
        break;
    }
    default:
        break;
    }
    return rf_take_str(&out);
}

StrView rf_format_impl_restriction(const RfCtx *ctx, const ImplRestriction *r) {
    if (!r->restricted) return sv_make("", 0);
    StrView path = spell_path(ctx, r->path, true);
    Str out = STR_INIT;
    rust_format_impl_spell(&out, path, r->shorthand);
    return rf_take_str(&out);
}

_Static_assert((int)CoroutineKind_None == (int)RUST_FORMAT_CORO_NONE, "coroutine kinds");
_Static_assert((int)CoroutineKind_Async == (int)RUST_FORMAT_CORO_ASYNC, "coroutine kinds");
_Static_assert((int)CoroutineKind_Gen == (int)RUST_FORMAT_CORO_GEN, "coroutine kinds");
_Static_assert((int)CoroutineKind_AsyncGen == (int)RUST_FORMAT_CORO_ASYNC_GEN, "coroutine kinds");
_Static_assert((int)Defaultness_Implicit == (int)RUST_FORMAT_DEFAULT_IMPLICIT, "defaultness kinds");
_Static_assert((int)Defaultness_Default == (int)RUST_FORMAT_DEFAULT_DEFAULT, "defaultness kinds");
_Static_assert((int)Defaultness_Final == (int)RUST_FORMAT_DEFAULT_FINAL, "defaultness kinds");
_Static_assert((int)Safety_Default == (int)RUST_FORMAT_SAFETY_DEFAULT, "safety kinds");
_Static_assert((int)Safety_Unsafe == (int)RUST_FORMAT_SAFETY_UNSAFE, "safety kinds");
_Static_assert((int)Safety_Safe == (int)RUST_FORMAT_SAFETY_SAFE, "safety kinds");
_Static_assert((int)RF_FCCK_END_STRING == (int)RUST_CODE_STRING_END, "FullCodeCharKind order");

StrView rf_format_coro(const CoroutineKind *k) { return sv_from_cstr(rust_format_coro_word(k->kind)); }
StrView rf_format_constness(const Constness *c) { return sv_from_cstr(rust_format_const_word(c->yes, false)); }
StrView rf_format_constness_right(const Constness *c) { return sv_from_cstr(rust_format_const_word(c->yes, true)); }
StrView rf_format_defaultness(const Defaultness *d) { return sv_from_cstr(rust_format_default_word(d->kind)); }
StrView rf_format_safety(const Safety *s) { return sv_from_cstr(rust_format_safety_word(s->kind)); }
StrView rf_format_auto(bool is_auto) { return sv_from_cstr(rust_format_auto_word(is_auto)); }
StrView rf_format_mutability(Mutability m) {
    return sv_from_cstr(rust_format_mutability_word(false, m == Mutability_Mut));
}

RfPinMut rf_format_pinnedness_and_mutability(Pinnedness p, Mutability m) {
    bool pinned = p == Pinnedness_Pinned;
    RfPinMut r;
    r.pinnedness = sv_from_cstr(rust_format_pin_word(pinned));
    r.mutability = sv_from_cstr(rust_format_mutability_word(pinned, m == Mutability_Mut));
    return r;
}

StrView rf_format_extern(const RfCtx *ctx, const Extern *ext, bool explicit_abi) {
    (void)ctx;
    Str out = STR_INIT;
    switch (ext->kind) {
    case Extern_Implicit:
        rust_format_extern_spell(&out, RUST_FORMAT_ABI_IMPLICIT, sv_make(NULL, 0), explicit_abi);
        break;
    case Extern_Explicit:
        rust_format_extern_spell(&out, RUST_FORMAT_ABI_EXPLICIT, ext->abi.symbol, explicit_abi);
        break;
    default:
        break;
    }
    return rf_take_str(&out);
}

typedef struct {
    const AttrVec *attrs;
    AttrVec selected;
} FilterAttrsEnv;

static uint8_t filter_attr_style(void *data, size_t index) {
    const FilterAttrsEnv *env = data;
    return env->attrs->items[index].style;
}

static void filter_attr_keep(void *data, size_t index) {
    FilterAttrsEnv *env = data;
    rf_push(&env->selected, env->attrs->items[index]);
}

AttrVec rf_filter_attributes(const AttrVec *attrs, AttrStyle style) {
    FilterAttrsEnv env = {attrs, {NULL, 0, 0}};
    rust_format_filter_attributes(attrs->len, style, filter_attr_style, filter_attr_keep, &env);
    return env.selected;
}
AttrVec rf_inner_attributes(const AttrVec *attrs) { return rf_filter_attributes(attrs, AttrStyle_Inner); }
AttrVec rf_outer_attributes(const AttrVec *attrs) { return rf_filter_attributes(attrs, AttrStyle_Outer); }

bool rf_is_single_line(StrView s) { return !rf_contains_char(s, '\n'); }

bool rf_first_line_contains_single_line_comment(StrView s) {
    return sv_find(rust_format_first_line(s), SV_LIT("//"), 0) != SV_NPOS;
}

bool rf_last_line_contains_single_line_comment(StrView s) {
    return sv_find(rust_format_last_content_line(s), SV_LIT("//"), 0) != SV_NPOS;
}

bool rf_is_attributes_extendable(StrView attrs_str) {
    return !rf_contains_char(attrs_str, '\n') && !rf_last_line_contains_single_line_comment(attrs_str);
}

size_t rf_first_line_width(StrView s) { return rust_format_first_line_width(s); }

size_t rf_last_line_width(StrView s) { return rust_format_last_line_width(s); }

size_t rf_last_line_used_width(StrView s, size_t offset) {
    StrView line = rust_format_last_line(s);
    return rust_format_display_width(line) + (line.len == s.len ? offset : 0);
}

size_t rf_trimmed_last_line_width(StrView s) {
    StrView line = rust_format_last_line(s);
    return rust_format_display_width(rust_format_trim_end(rust_format_trim_start(line)));
}

bool rf_last_line_extendable(StrView s) { return rust_format_last_line_extendable(s); }

typedef struct {
    const RfCtx *rewrite;
} ContainsSkipEnv;

static RustFormatSkipMeta contains_skip_inspect(void *data, const void *opaque) {
    const ContainsSkipEnv *env = data;
    const RfMetaItem *item = opaque;
    RustFormatSkipMeta r = {{NULL, 0}, NULL};
    if (item->kind == RF_META_WORD) {
        r.word = rf_path_to_string(env->rewrite, item->path);
        return r;
    }
    if (item->kind == RF_META_LIST && item->path->segments.len == 1 &&
        sv_eq(item->path->segments.items[0].ident.name, SV_LIT("cfg_attr")) && item->list.len == 2 &&
        !item->list.items[1].is_lit) {
        r.nested = item->list.items[1].mi;
        return r;
    }
    return r;
}

bool rf_contains_skip(const RfCtx *ctx, const AttrVec *attrs) {
    ContainsSkipEnv env = {ctx};
    for (size_t i = 0; i < attrs->len; i++) {
        const Attribute *attr = &attrs->items[i];
        if (attr->is_doc_comment) continue;
        if (rust_format_skip_meta(rf_parse_meta(ctx, attr), contains_skip_inspect, &env)) return true;
    }
    return false;
}

bool rf_semicolon_for_expr(const RfCtx *ctx, const Expr *expr) {
    return rust_format_trailing_semicolon(expr->kind, ctx->is_macro_def, rf_config_trailing_semicolon(ctx->config));
}

const Expr *rf_stmt_expr(const Stmt *stmt) { return stmt->kind == RUST_AST_STMT_Expr ? stmt->expr : NULL; }

RfLfCrlf rf_count_lf_crlf(StrView input) {
    RustFormatNewlines counts = rust_format_count_lf_crlf(input);
    RfLfCrlf r = {counts.lf, counts.crlf};
    return r;
}

size_t rf_count_newlines(StrView input) {
    RustFormatNewlines counts = rust_format_count_lf_crlf(input);
    return counts.lf + counts.crlf;
}

RfOpt rf_wrap_str(StrView s, size_t max_width, RfShape shape) {
    if (rf_filtered_str_fits(s, max_width, shape)) return rf_some(s);
    return rf_none();
}

StrView rf_colon_spaces(const RfConfig *config) {
    (void)config;
    return SV_LIT(": ");
}

static RustFormatExprView expression_view(const void *opaque) {
    const Expr *node = opaque;
    RustFormatExprView v;
    v.lhs = node->lhs;
    v.rhs = node->rhs;
    v.closure_body = node->kind == RUST_AST_EXPR_Closure && node->closure ? node->closure->body : NULL;
    v.kind = node->kind;
    v.prefix_yield = node->yield_kind == YieldKind_Prefix;
    return v;
}

const Expr *rf_left_most_sub_expr(const Expr *e) {
    return (const Expr *)rust_format_leftmost_expr(e, expression_view);
}

bool rf_starts_with_newline(StrView s) {
    return rf_starts_with(s, SV_LIT("\n")) || rf_starts_with(s, SV_LIT("\r\n"));
}

bool rf_first_line_ends_with(StrView s, char c) {
    StrView line = rust_format_first_line(s);
    if (line.len < s.len && line.len && line.ptr[line.len - 1] == '\r') --line.len;
    return line.len && line.ptr[line.len - 1] == c;
}

bool rf_is_block_expr(const RfCtx *ctx, const Expr *expr, StrView repr) {
    return rust_format_is_block_expr(expr, repr, rf_config_tab_spaces(ctx->config), expression_view);
}

typedef struct {
    StrView text;
    RfClassifiedCharVec classes;
} TrailingSpaceEnv;

static RustFormatWhitespaceChar trailing_space_at(const void *opaque, size_t index) {
    const TrailingSpaceEnv *env = opaque;
    const RfClassifiedChar *ch = &env->classes.items[index];
    RustFormatWhitespaceChar r;
    r.text = sv_sub(env->text, ch->pos, ch->len);
    r.codepoint = ch->ch;
    r.in_string = ch->kind == RF_FCCK_IN_STRING;
    return r;
}

StrView rf_remove_trailing_white_spaces(StrView text) {
    TrailingSpaceEnv env;
    env.text = text;
    env.classes = rf_char_classes(text);
    Str out = STR_INIT;
    str_reserve(&out, text.len);
    rust_format_remove_trailing_space(&out, env.classes.len, trailing_space_at, &env);
    return rf_take_str(&out);
}

typedef struct {
    RfLineClassVec lines;
    bool modern;
} LayoutEnv;

static RustFormatLayoutLine layout_line_at(const void *opaque, size_t index) {
    const LayoutEnv *env = opaque;
    const RfLineClass *line = &env->lines.items[index];
    RfFullCodeCharKind kind = line->kind;
    bool preserve = kind == RF_FCCK_IN_STRING || (env->modern && kind == RF_FCCK_IN_STRING_COMMENTED);
    bool string_content =
        preserve || kind == RF_FCCK_END_STRING || (env->modern && kind == RF_FCCK_END_STRING_COMMENTED);
    RustFormatLayoutLine r;
    r.text = line->line;
    r.preserve = preserve;
    r.string_content = string_content;
    return r;
}

RfOpt rf_trim_left_preserve_layout(StrView orig, RfIndent indent, const RfConfig *config) {
    LayoutEnv env;
    env.lines = rf_line_classes(orig);
    env.modern = rf_config_style_edition(config) >= RF_STYLE_2024;
    Str out = STR_INIT;
    bool ok = rust_format_trim_left_layout(&out, env.lines.len, rf_indent_width(indent),
                                           rf_config_tab_spaces(config), layout_line_at, &env);
    StrView text = rf_take_str(&out);
    return ok ? rf_some(text) : rf_none();
}

bool rf_indent_next_line(RfFullCodeCharKind kind, StrView line, const RfConfig *config) {
    (void)line;
    if (rf_fcck_is_string(kind)) return false;  // format_strings = false
    if (rf_config_style_edition(config) >= RF_STYLE_2024) return !rf_fcck_is_commented_string(kind);
    return true;
}

bool rf_is_empty_line(StrView s) { return rf_trim_start(s).len == 0; }
