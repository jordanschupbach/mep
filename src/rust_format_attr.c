// rust_format_attr.c -- rustfmt's attr.rs (plus rustc_ast's
// `Attribute::meta()` / `meta_item_list()`, which build MetaItems from an
// attribute's tokens).
// Ported from rustfmt (rust-lang/rust 1.97.1 src/tools/rustfmt, MIT OR Apache-2.0).
// See rust_format_internal.h for the conventions.
#include "rust_format_internal.h"
#include "rust_format_attr_core.h"

// ===========================================================================
// rustc_ast attr/mod.rs: MetaItem::from_tokens and friends, over the flat
// token vector of the file (delimiters are tokens; `partner` pairs them).

typedef struct {
    const ParseResult *pr;
    Arena *arena;
} MetaParser;

static const Token *mp_tok(const MetaParser *p, uint32_t i) { return &p->pr->tokens.items[i]; }
static bool mp_is_open(Tok k) { return rust_format_meta_open((uint8_t)k); }
static bool mp_has_partner(const MetaParser *p, uint32_t i) {
    return mp_is_open(mp_tok(p, i)->kind) && i < p->pr->partner.len && p->pr->partner.items[i] != UINT32_MAX;
}
// The token tree at `i`: one token, or a delimited group up to its partner.
static uint32_t mp_tree_end(const MetaParser *p, uint32_t i) {
    if (mp_has_partner(p, i)) return p->pr->partner.items[i] + 1;
    return i + 1;
}
static Span mp_tree_span(const MetaParser *p, uint32_t i) {
    if (mp_has_partner(p, i)) return span_to(mp_tok(p, i)->span, mp_tok(p, p->pr->partner.items[i])->span);
    return mp_tok(p, i)->span;
}

static bool mp_lit_ok(const Lit *lit) {
    return rust_format_meta_literal((uint8_t)lit->kind, lit->symbol, lit->suffix);
}

// MetaItemLit::from_token: token::Lit::from_token then LitKind::from_token_lit(..).ok().
static bool mp_lit_from_token(const Token *t, Lit *out) {
    Lit lit = INIT_Lit;
    if (t->kind == RUST_TOK_Literal) {
        lit.kind = t->lit;
        lit.symbol = t->sym;
        lit.suffix = t->suffix;
        lit.n_hashes = t->n_hashes;
        lit.span = t->span;
    } else if (t->kind == RUST_TOK_Ident && !t->raw && (t->kw == RUST_KW_True || t->kw == RUST_KW_False)) {
        lit.kind = RUST_LIT_Bool;
        lit.symbol = t->sym;
        lit.span = t->span;
    } else {
        return false;
    }
    if (!mp_lit_ok(&lit)) return false;
    *out = lit;
    return true;
}

static uint8_t mp_token_at(const void *opaque, uint32_t index);
static bool mp_list_from_tokens(const MetaParser *p, uint32_t lo, uint32_t hi, RfMetaItemInnerVec *out);
static RfMetaItem *mp_meta_item_from_tokens(const MetaParser *p, uint32_t *i, uint32_t hi);

// All the callback contexts below start with the parser pointer.
static uint8_t mp_token_at(const void *opaque, uint32_t index) {
    const MetaParser *p = *(const MetaParser *const *)opaque;
    return (uint8_t)mp_tok(p, index)->kind;
}

// MetaItemInner::from_tokens
static bool mp_inner_from_tokens(const MetaParser *p, uint32_t *i, uint32_t hi, RfMetaItemInner *out) {
    if (*i < hi && !mp_is_open(mp_tok(p, *i)->kind)) {
        Lit lit;
        if (mp_lit_from_token(mp_tok(p, *i), &lit)) {
            (*i)++;
            RfMetaItemInner r = {true, lit, NULL, lit.span};
            *out = r;
            return true;
        }
    }
    RfMetaItem *mi = mp_meta_item_from_tokens(p, i, hi);
    if (!mi) return false;
    RfMetaItemInner r = {false, INIT_Lit, mi, mi->span};
    *out = r;
    return true;
}

typedef struct {
    const MetaParser *parser;
    RfMetaItemInnerVec items;
} ListEnv;

static bool mp_list_item(void *opaque, uint32_t *index, uint32_t end) {
    ListEnv *c = opaque;
    RfMetaItemInner item;
    if (!mp_inner_from_tokens(c->parser, index, end, &item)) return false;
    arena_push(c->parser->arena, &c->items, item);
    return true;
}

// MetaItemKind::list_from_tokens over tokens [lo, hi).
static bool mp_list_from_tokens(const MetaParser *p, uint32_t lo, uint32_t hi, RfMetaItemInnerVec *out) {
    ListEnv state = {p, {NULL, 0, 0}};
    bool valid = rust_format_meta_list(lo, hi, mp_token_at, mp_list_item, &state);
    if (!valid) return false;
    *out = state.items;
    return true;
}

static PathSegment mp_segment(StrView name, Span span, bool raw) {
    PathSegment seg;
    seg.ident.name = name;
    seg.ident.span = span;
    seg.ident.raw = raw;
    seg.args = NULL;
    return seg;
}

typedef struct {
    const MetaParser *parser;
    Path *path;
} PathEnv;

static void mp_path_segment(void *opaque, uint32_t index, bool root) {
    PathEnv *c = opaque;
    const Token *t = mp_tok(c->parser, index);
    arena_push(c->parser->arena, &c->path->segments,
               mp_segment(root ? SV_LIT("{{root}}") : t->sym, t->span, !root && t->raw));
}

typedef struct {
    const MetaParser *parser;
    RfMetaItem *meta;
} KindEnv;

static uint32_t mp_kind_tree_end(void *opaque, uint32_t index) {
    return mp_tree_end(((KindEnv *)opaque)->parser, index);
}

static bool mp_kind_list(void *opaque, uint32_t open, uint32_t end) {
    KindEnv *c = opaque;
    Span span = mp_tree_span(c->parser, open);
    RfMetaItemInnerVec list;
    if (!mp_list_from_tokens(c->parser, open + 1, end - 1, &list)) return false;
    c->meta->list = list;
    c->meta->list_span = span;
    return true;
}

static bool mp_kind_value(void *opaque, uint32_t index) {
    KindEnv *c = opaque;
    Lit lit;
    if (!mp_lit_from_token(mp_tok(c->parser, index), &lit)) return false;
    c->meta->value = lit;
    return true;
}

static const RustFormatMetaValueOps KIND_OPS = {mp_token_at, mp_kind_tree_end, mp_kind_list, mp_kind_value};

// MetaItemKind::from_tokens
static bool mp_kind_from_tokens(const MetaParser *p, uint32_t *i, uint32_t hi, RfMetaItem *mi) {
    KindEnv state = {p, mi};
    switch (rust_format_meta_value(i, hi, &KIND_OPS, &state)) {
    case RUST_META_WORD: mi->kind = RF_META_WORD; return true;
    case RUST_META_LIST: mi->kind = RF_META_LIST; return true;
    case RUST_META_VALUE: mi->kind = RF_META_NAME_VALUE; return true;
    default: return false;
    }
}

// MetaItem::from_tokens
static RfMetaItem *mp_meta_item_from_tokens(const MetaParser *p, uint32_t *i, uint32_t hi) {
    if (*i >= hi) return NULL;
    const Token *first = mp_tok(p, *i);
    if (first->kind != RUST_TOK_Ident && first->kind != RUST_TOK_PathSep) return NULL;
    Path *path = arena_calloc(p->arena, 1, sizeof(Path));
    PathEnv state = {p, path};
    if (!rust_format_meta_path(i, hi, mp_token_at, mp_path_segment, &state)) return NULL;
    path->span = span_with_hi(first->span, path->segments.items[path->segments.len - 1].ident.span.hi);
    RfOptU32 list_closing_paren_pos = {false, 0};
    if (*i < hi) {
        list_closing_paren_pos.has = true;
        list_closing_paren_pos.v = mp_tree_span(p, *i).hi;
    }
    RfMetaItem *mi = arena_calloc(p->arena, 1, sizeof(RfMetaItem));
    mi->value = (Lit)INIT_Lit;
    mi->path = path;
    if (!mp_kind_from_tokens(p, i, hi, mi)) return NULL;
    uint32_t end;
    switch (mi->kind) {
    case RF_META_NAME_VALUE: end = mi->value.span.hi; break;
    case RF_META_LIST: end = list_closing_paren_pos.has ? list_closing_paren_pos.v : path->span.hi; break;
    default: end = path->span.hi; break;
    }
    mi->span = span_with_hi(path->span, end);
    return mi;
}

RfMetaItem *rf_parse_meta(const RfCtx *ctx, const Attribute *attr) {
    if (attr->is_doc_comment || attr->path == NULL) return NULL;
    MetaParser p = {ctx->pr, rf_ctx_arena(ctx)};
    // AttrItem::meta_kind -> MetaItemKind::from_attr_args
    RfMetaItem *mi = arena_calloc(rf_ctx_arena(ctx), 1, sizeof(RfMetaItem));
    mi->value = (Lit)INIT_Lit;
    switch (attr->args.kind) {
    case AttrArgs_Empty: mi->kind = RF_META_WORD; break;
    case AttrArgs_Delimited: {
        if (attr->args.delim.delim != DelimKind_Paren) return NULL;
        RfMetaItemInnerVec list;
        if (!mp_list_from_tokens(&p, attr->args.delim.tok_lo, attr->args.delim.tok_hi, &list)) return NULL;
        mi->kind = RF_META_LIST;
        mi->list = list;
        mi->list_span = delim_args_span(&attr->args.delim);
        break;
    }
    case AttrArgs_Eq: {
        const Expr *e = attr->args.expr;
        if (e == NULL || e->kind != RUST_AST_EXPR_Lit) return NULL;
        Lit lit = e->lit;
        lit.span = e->span;
        if (!mp_lit_ok(&lit)) return NULL;
        mi->kind = RF_META_NAME_VALUE;
        mi->value = lit;
        break;
    }
    default: break;
    }
    // AttrItem::meta: unsafety is Default, the path is the attribute's, the span the attribute's.
    mi->path = attr->path;
    mi->span = attr->span;
    return mi;
}

// Attribute::meta_item_list(): a parenthesised meta-item list, else None.
static bool meta_item_list(const RfCtx *ctx, const Attribute *attr, RfMetaItemInnerVec *out) {
    if (attr->is_doc_comment || attr->path == NULL) return false;
    if (attr->args.kind != AttrArgs_Delimited || attr->args.delim.delim != DelimKind_Paren) return false;
    MetaParser p = {ctx->pr, rf_ctx_arena(ctx)};
    return mp_list_from_tokens(&p, attr->args.delim.tok_lo, attr->args.delim.tok_hi, out);
}

// Attribute::name(): the name of a one-segment path (Symbol: without `r#`).
static RfOpt attr_name(const Attribute *attr) {
    if (attr->is_doc_comment || attr->path == NULL || attr->path->segments.len != 1) return rf_none();
    return rf_some(attr->path->segments.items[0].ident.name);
}

Span rf_spanned_meta_item_inner(const RfMetaItemInner *x) { return x->is_lit ? x->lit.span : x->mi->span; }

// ===========================================================================
// attr.rs

static const AttrVec k_empty_attrs = {NULL, 0, 0};

/// Returns attributes on the given statement.
const AttrVec *rf_get_attrs_from_stmt(const Stmt *stmt) {
    switch (stmt->kind) {
    case RUST_AST_STMT_Let: return &stmt->local->attrs;
    case RUST_AST_STMT_Item: return &stmt->item->attrs;
    case RUST_AST_STMT_Expr:
    case RUST_AST_STMT_Semi: return &stmt->expr->attrs;
    case RUST_AST_STMT_MacCall: return &stmt->mac->attrs;
    case RUST_AST_STMT_Empty: return &k_empty_attrs;
    default: break;
    }
    return &k_empty_attrs;
}

Span rf_get_span_without_attrs(const Stmt *stmt) {
    switch (stmt->kind) {
    case RUST_AST_STMT_Let: return stmt->local->span;
    case RUST_AST_STMT_Item: return stmt->item->span;
    case RUST_AST_STMT_Expr:
    case RUST_AST_STMT_Semi: return stmt->expr->span;
    case RUST_AST_STMT_MacCall: {
        const MacCall *m = stmt->mac->mac;
        return span_to(m->path->span, delim_args_span(&m->args));  // MacCall::span()
    }
    case RUST_AST_STMT_Empty: return stmt->span;
    default: break;
    }
    return stmt->span;
}

/// Returns attributes that are within `outer_span`.
AttrVec rf_filter_inline_attrs(const AttrVec *attrs, Span outer_span) {
    AttrVec out = {NULL, 0, 0};
    for (size_t i = 0; i < attrs->len; i++) {
        const Attribute *a = &attrs->items[i];
        if (outer_span.lo <= a->span.lo && a->span.hi <= outer_span.hi) rf_push(&out, *a);
    }
    return out;
}

// attr.has_name(sym::derive): a one-segment, arg-free path `derive`.
static bool is_derive(const Attribute *attr) {
    return !attr->is_doc_comment && attr->path != NULL && attr->path->segments.len == 1 &&
           attr->path->segments.items[0].args == NULL && sv_eq_cstr(attr->path->segments.items[0].ident.name, "derive");
}

static StrView attr_prefix(const Attribute *attr) {
    return attr->style == AttrStyle_Inner ? SV_LIT("#!") : SV_LIT("#");
}

// The shape of the arguments to a function-like attribute.
static RfOptShape argument_shape(size_t left, size_t right, bool combine, RfShape shape, const RfCtx *ctx) {
    (void)right;
    // IndentStyle::Block (non-default config: indent_style = Visual)
    if (combine) return rf_shape_offset_left(shape, left);
    return rf_some_shape(
        rf_shape_with_max_width(rf_shape_block_indent(shape, rf_config_tab_spaces(ctx->config)), ctx->config));
}

typedef struct {
    const RfCtx *ctx;
    const Span *spans;
} DeriveEnv;

static uint32_t derive_lo(void *env, size_t i) { return ((DeriveEnv *)env)->spans[i].lo; }
static uint32_t derive_hi(void *env, size_t i) { return ((DeriveEnv *)env)->spans[i].hi; }
static RfResult derive_item(void *env, size_t i) {
    DeriveEnv *e = env;
    return rf_ok(rf_ctx_snippet(e->ctx, e->spans[i]));
}

static RfOpt format_derive(const Attribute *derives, size_t n, RfShape shape, const RfCtx *ctx) {
    // Collect all items from all attributes
    RfListItemVec all_items = {NULL, 0, 0};
    for (size_t k = 0; k < n; k++) {
        const Attribute *attr = &derives[k];
        // Parse the derive items and extract the span for each item; if any
        // attribute is not parseable, none of the attributes will be
        // reformatted.
        RfMetaItemInnerVec list;
        if (!meta_item_list(ctx, attr, &list)) return rf_none();
        ARRAY(Span) item_spans = {NULL, 0, 0};
        for (size_t m = 0; m < list.len; m++) rf_push(&item_spans, rf_spanned_meta_item_inner(&list.items[m]));
        DeriveEnv env = {ctx, item_spans.items};
        RfListItemVec items = rf_itemize_list(
            ctx->snippet_provider, item_spans.len, SV_LIT(")"), SV_LIT(","), derive_lo, derive_hi, derive_item, &env,
            // We update derive attribute spans to start after the opening '('
            // This helps us focus parsing to just what's inside #[derive(...)]
            rf_sp_span_after(ctx->snippet_provider, attr->span, SV_LIT("(")), attr->span.hi, false);
        for (size_t m = 0; m < items.len; m++) rf_push(&all_items, items.items[m]);
    }

    // Collect formatting parameters.
    StrView prefix = attr_prefix(&derives[0]);
    RfOptShape arg_shape =
        argument_shape(SV_LIT("[derive()]").len + prefix.len, SV_LIT(")]").len, false, shape, ctx);
    if (!arg_shape.has) return rf_none();
    RfOptShape ols = rf_shape_offset_left(shape, SV_LIT("[derive()]").len + prefix.len);
    if (!ols.has) return rf_none();
    ols = rf_shape_sub_width(ols.v, SV_LIT("()]").len);
    if (!ols.has) return rf_none();
    size_t one_line_budget = ols.v.width;

    RfDefinitiveListTactic tactic = rf_definitive_tactic(all_items.items, all_items.len,
                                                         rf_lt(RF_LT_HORIZONTAL_VERTICAL), RF_SEPARATOR_COMMA,
                                                         arg_shape.v.width);
    // IndentStyle::Block: we always add the trailing comma and remove it if it is not needed.
    RfSeparatorTactic trailing_separator = RF_SEP_TACTIC_ALWAYS;

    // Format the collection of items.
    RfListFormatting fmt = rf_list_formatting_new(arg_shape.v, ctx->config);
    fmt.tactic = tactic;
    fmt.trailing_separator = trailing_separator;
    fmt.ends_with_newline = false;
    RfResult item_rw = rf_write_list(&all_items, &fmt);
    if (!item_rw.ok) return rf_none();
    StrView item_str = item_rw.v;

    StrView inner = rf_indent_to_string_with_newline(arg_shape.v.indent, ctx->config);
    StrView outer = rf_indent_to_string_with_newline(shape.indent, ctx->config);
    Str out = STR_INIT;
    rust_format_spell_derive(&out, prefix, item_str, inner, outer, one_line_budget);
    return rf_some(rf_take_str(&out));
}

RfResult rf_rewrite_meta_item_inner(const RfCtx *ctx, const RfMetaItemInner *x, RfShape shape) {
    if (!x->is_lit) return rf_rewrite_meta_item(ctx, x->mi, shape);
    return rf_rewrite_literal(ctx, &x->lit, x->lit.span, shape);
}

RfResult rf_rewrite_meta_item(const RfCtx *ctx, const RfMetaItem *x, RfShape shape) {
    switch (x->kind) {
    case RF_META_WORD: return rf_rewrite_path(ctx, RF_PATH_CTX_TYPE, NULL, x->path, shape);
    case RF_META_LIST: {
        RfResult path = rf_rewrite_path(ctx, RF_PATH_CTX_TYPE, NULL, x->path, shape);
        if (!path.ok) return path;
        bool has_trailing_comma = rf_span_ends_with_comma(ctx, x->span);
        RfRwNodeVec items = {NULL, 0, 0};
        for (size_t i = 0; i < x->list.len; i++) rf_push(&items, rf_rw_meta_item_inner(&x->list.items[i]));
        // 1 = "]"
        RfOptShape sh = rf_shape_sub_width(shape, 1);
        if (!sh.has) return rf_err(rf_shape_exceeds(shape, x->span));
        RfOptSeparatorTactic force = {true, has_trailing_comma ? RF_SEP_TACTIC_ALWAYS : RF_SEP_TACTIC_NEVER};
        return rf_rewrite_with_parens(ctx, path.v, &items, sh.v, x->span, rf_config_attr_fn_like_width(ctx->config),
                                      force);
    }
    case RF_META_NAME_VALUE: {
        RfResult path = rf_rewrite_path(ctx, RF_PATH_CTX_TYPE, NULL, x->path, shape);
        if (!path.ok) return path;
        // 3 = ` = `
        RfOptShape lit_shape = rf_shape_shrink_left(shape, path.v.len + 3);
        if (!lit_shape.has) return rf_err(rf_shape_exceeds(shape, x->span));
        // `rewrite_literal` returns `None` when `lit` exceeds max
        // width. Since a literal is basically unformattable unless it
        // is a string literal (and only if `format_strings` is set),
        // we might be better off ignoring the fact that the attribute
        // is longer than the max width and continue on formatting.
        // See #2479 for example.
        RfResult value = rf_rewrite_literal(ctx, &x->value, x->value.span, lit_shape.v);
        StrView v = value.ok ? value.v : rf_ctx_snippet(ctx, x->value.span);
        return rf_ok(rf_concat3(path.v, SV_LIT(" = "), v));
    }
    default: break;
    }
    return rf_err_unknown();
}

RfResult rf_rewrite_attribute(const RfCtx *ctx, const Attribute *x, RfShape shape) {
    StrView snippet = rf_ctx_snippet(ctx, x->span);
    if (x->is_doc_comment) return rf_rewrite_doc_comment(snippet, rf_shape_comment(shape, ctx->config), ctx->config);
    RfOpt name = attr_name(x);
    bool should_skip = name.has ? rf_skip_names_skip(&ctx->skip_context.attributes, name.v) : false;
    StrView prefix = attr_prefix(x);

    if (should_skip || rf_contains_comment(snippet)) return rf_ok(snippet);

    const RfMetaItem *meta = rf_parse_meta(ctx, x);
    if (meta) {
        // non-default config: normalize_doc_attributes
        // 1 = `[`
        RfOptShape sh = rf_shape_offset_left(shape, prefix.len + 1);
        if (!sh.has) return rf_err(rf_shape_exceeds(shape, x->span));
        RfResult rw = rf_rewrite_meta_item(ctx, meta, sh.v);
        if (!rw.ok) return rf_ok(snippet);
        if (x->unsafety.kind == Safety_Unsafe)
            return rf_ok(rf_concat4(prefix, SV_LIT("[unsafe("), rw.v, SV_LIT(")]")));
        return rf_ok(rf_concat4(prefix, SV_LIT("["), rw.v, SV_LIT("]")));
    }
    return rf_ok(snippet);
}

RfResult rf_rewrite_attrs(const RfCtx *ctx, const AttrVec *attrs, RfShape shape) {
    return rf_rewrite_attr_slice(ctx, attrs->items, attrs->len, shape);
}

typedef struct {
    const RfCtx *rewrite;
    const Attribute *attrs;
    RfShape shape;
    RfResult result;
} AttrsEnv;

static Span attrs_gap(const AttrsEnv *c, size_t after) {
    return rf_mk_sp(c->attrs[after].span.hi, c->attrs[after + 1].span.lo);
}

static uint8_t attrs_kind(void *data, size_t index) {
    const Attribute *attr = &((const AttrsEnv *)data)->attrs[index];
    if (attr->is_doc_comment) return RUST_ATTR_DOC;
    return is_derive(attr) ? RUST_ATTR_DERIVE : RUST_ATTR_REGULAR;
}

static StrView attrs_gap_text(void *data, size_t after) {
    const AttrsEnv *c = data;
    return rf_ctx_snippet(c->rewrite, attrs_gap(c, after));
}

static bool attrs_rewrite(void *data, size_t start, size_t count, uint8_t kind, Str *out) {
    AttrsEnv *c = data;
    if (kind == RUST_ATTR_DOC) {
        RfBuf snippet = RF_BUF_INIT;
        for (size_t i = 0; i < count; ++i) {
            if (i) rf_buf_push_char(&snippet, '\n');
            rf_buf_push(&snippet, rf_ctx_snippet(c->rewrite, c->attrs[start + i].span));
        }
        c->result = rf_rewrite_doc_comment(rf_buf_view(&snippet), rf_shape_comment(c->shape, c->rewrite->config),
                                           c->rewrite->config);
    } else if (kind == RUST_ATTR_DERIVE) {
        c->result = rf_unknown_error(format_derive(c->attrs + start, count, c->shape, c->rewrite));
    } else {
        c->result = rf_rewrite_attribute(c->rewrite, c->attrs + start, c->shape);
    }
    if (!c->result.ok) return false;
    str_append(out, c->result.v);
    return true;
}

static bool attrs_recover(void *data, size_t after, StrView *comment) {
    AttrsEnv *c = data;
    c->result = rf_recover_missing_comment_in_span(attrs_gap(c, after), rf_shape_with_max_width(c->shape, c->rewrite->config),
                                                   c->rewrite, 0);
    if (!c->result.ok) return false;
    *comment = c->result.v;
    return true;
}

static const RustFormatAttrRewriteOps ATTRS_OPS = {attrs_kind, attrs_gap_text, attrs_rewrite, attrs_recover};

// impl Rewrite for [ast::Attribute]
RfResult rf_rewrite_attr_slice(const RfCtx *ctx, const Attribute *attrs, size_t n, RfShape shape) {
    if (n == 0) return rf_ok(SV_LIT(""));

    AttrsEnv state = {ctx, attrs, shape, rf_err_unknown()};
    bool merge_derives =
        !rf_skip_names_skip(&ctx->skip_context.attributes, SV_LIT("derive")) && rf_config_merge_derives(ctx->config);
    StrView indent = rf_indent_to_string(shape.indent, ctx->config);
    Str out = STR_INIT;
    bool ok = rust_format_rewrite_attrs(&out, n, merge_derives, indent, &ATTRS_OPS, &state);
    StrView text = rf_take_str(&out);
    return ok ? rf_ok(text) : state.result;
}
