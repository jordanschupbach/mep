// rust_format_chains.c -- rustfmt's chains.rs
// Ported from rustfmt (rust-lang/rust 1.97.1 src/tools/rustfmt, MIT OR Apache-2.0).
// See rust_format_internal.h for the conventions.
//
// Formatting of chained expressions, i.e., expressions that are chained by
// dots: struct and enum field access, method calls, and try shorthand (`?`).
// Whenever possible the entire chain is put on a single line; if that fails,
// each subexpression goes on its own line.
//
// Only ChainFormatterBlock is ported: ChainFormatterVisual (and
// get_visual_style_child_shape) is used only with indent_style = Visual
// (non-default config: indent_style).
#include "rust_format_internal.h"
#include "rust_format_chain_core.h"

// Result<(), RewriteError>: has == false is Ok(()).
typedef struct {
    bool has;
    RfRewriteError err;
} UnitResult;

static UnitResult unit_ok(void) {
    UnitResult r;
    r.has = false;
    r.err = rf_error_unknown();
    return r;
}

static UnitResult unit_err(RfRewriteError e) {
    UnitResult r;
    r.has = true;
    r.err = e;
    return r;
}

// A non-NULL view (a C++ std::string's data() is never null).
static StrView present(StrView s) { return s.ptr ? s : sv_make("", 0); }

static RustFormatShape c_shape(RfShape s) {
    RustFormatShape r = {s.width, {s.indent.block_indent, s.indent.alignment}, s.offset};
    return r;
}

static RfShape rf_shape_from_c(RustFormatShape s) {
    RfShape r = {s.width, rf_indent_new(s.indent.block, s.indent.alignment), s.offset};
    return r;
}

/// Provides the original input contents from the span of a chain element with
/// trailing spaces trimmed.
static RfOpt format_overflow_style(Span span, const RfCtx *context) {
    RfOpt s = rf_sp_span_to_snippet(context->snippet_provider, span);
    if (!s.has) return rf_none();
    StrViewVec ls = rf_lines(s.v);
    StrViewVec parts = {NULL, 0, 0};
    for (size_t i = 0; i < ls.len; i++) rf_push(&parts, rf_trim_end(ls.items[i]));
    return rf_some(rf_join(&parts, SV_LIT("\n")));
}

static RfShape get_block_child_shape(bool prev_ends_with_block, const RfCtx *context, RfShape shape) {
    return rf_shape_with_max_width(prev_ends_with_block ? rf_shape_block_indent(shape, 0)
                                                        : rf_shape_block_indent(shape, rf_config_tab_spaces(context->config)),
                                   context->config);
}

// get_visual_style_child_shape: only for indent_style = Visual (non-default config: indent_style).

typedef enum { COMMENT_POS_BACK, COMMENT_POS_TOP } CommentPosition;

/// Information about an expression in a chain.
typedef struct {
    const Expr *expr;
    bool is_method_call_receiver;
} SubExpr;
typedef ARRAY(SubExpr) SubExprVec;

typedef enum {
    CIK_PARENT,
    CIK_METHOD_CALL,
    CIK_STRUCT_FIELD,
    CIK_TUPLE_FIELD,
    CIK_AWAIT,
    CIK_USE,
    CIK_YIELD,
    CIK_COMMENT,
} ChainItemKindTag;

typedef ARRAY(const GenericArg *) GenericArgRefVec;

typedef struct {
    ChainItemKindTag tag;
    // Parent { expr, parens }
    const Expr *expr;
    bool parens;
    // MethodCall(segment, types, args)
    const PathSegment *segment;
    GenericArgRefVec types;
    const ExprPtrVec *args;
    // StructField(ident) / TupleField(ident, nested)
    Ident ident;
    bool nested;
    // Comment(comment, pos)
    StrView comment;
    CommentPosition pos;
} ChainItemKind;

static ChainItemKind chain_item_kind_default(void) {
    ChainItemKind k;
    k.tag = CIK_PARENT;
    k.expr = NULL;
    k.parens = false;
    k.segment = NULL;
    k.types.items = NULL;
    k.types.len = 0;
    k.types.cap = 0;
    k.args = NULL;
    k.ident.name = sv_make("", 0);
    k.ident.span.lo = 0;
    k.ident.span.hi = 0;
    k.ident.raw = false;
    k.nested = false;
    k.comment = sv_make("", 0);
    k.pos = COMMENT_POS_BACK;
    return k;
}

static bool should_add_parens(const Expr *expr, const RfCtx *context);

// ChainItemKind::is_block_like
static bool is_block_like(const ChainItemKind *k, const RfCtx *context, StrView reps) {
    switch (k->tag) {
    case CIK_PARENT: return rf_is_block_expr(context, k->expr, reps);
    default: return false;
    }
}

// ChainItemKind::is_tup_field_access
static bool is_tup_field_access(const Expr *expr) {
    if (expr->kind != RUST_AST_EXPR_Field) return false;
    for (size_t i = 0; i < expr->ident.name.len; i++) {
        char c = expr->ident.name.ptr[i];
        if (c < '0' || c > '9') return false;
    }
    return true;
}

/// An expression plus trailing `?`s to be formatted together.
typedef struct {
    ChainItemKind kind;
    size_t tries;
    Span span;
} ChainItem;
typedef ARRAY(ChainItem) ChainItemVec;

// ChainItemKind::from_ast (returns the kind and its span through *span_out)
static ChainItemKind chain_item_kind_from_ast(const RfCtx *context, const Expr *expr, bool is_method_call_receiver,
                                              Span *span_out) {
    ChainItemKind kind = chain_item_kind_default();
    Span span = {0, 0};
    switch (expr->kind) {
    case RUST_AST_EXPR_MethodCall: {
        kind.tag = CIK_METHOD_CALL;
        if (expr->seg.args && expr->seg.args->kind == GenericArgs_AngleBracketed) {
            const AngleBracketedArgVec *args = &expr->seg.args->args;
            for (size_t i = 0; i < args->len; i++)
                if (!args->items[i].is_constraint) rf_push(&kind.types, &args->items[i].arg);
        }
        kind.segment = &expr->seg;
        kind.args = &expr->exprs;
        span = rf_mk_sp(expr->lhs->span.hi, expr->span.hi);
        break;
    }
    case RUST_AST_EXPR_Field: {
        if (is_tup_field_access(expr)) {
            kind.tag = CIK_TUPLE_FIELD;
            kind.nested = is_tup_field_access(expr->lhs);
        } else {
            kind.tag = CIK_STRUCT_FIELD;
        }
        kind.ident = expr->ident;
        span = rf_mk_sp(expr->lhs->span.hi, expr->ident.span.hi);
        break;
    }
    case RUST_AST_EXPR_Await:
        kind.tag = CIK_AWAIT;
        span = rf_mk_sp(expr->lhs->span.hi, expr->span.hi);
        break;
    case RUST_AST_EXPR_Use:
        kind.tag = CIK_USE;
        span = rf_mk_sp(expr->lhs->span.hi, expr->span.hi);
        break;
    case RUST_AST_EXPR_Yield:
        if (expr->yield_kind == YieldKind_Postfix && expr->lhs) {
            kind.tag = CIK_YIELD;
            span = rf_mk_sp(expr->lhs->span.hi, expr->span.hi);
            break;
        }
        goto parent_kind;
    default:
    parent_kind:
        kind.tag = CIK_PARENT;
        kind.expr = expr;
        kind.parens = is_method_call_receiver && should_add_parens(expr, context);
        *span_out = expr->span;
        return kind;
    }

    // Remove comments from the span.
    uint32_t lo = rf_sp_span_before(context->snippet_provider, span, SV_LIT("."));
    *span_out = rf_mk_sp(lo, span.hi);
    return kind;
}

static ChainItem chain_item_make(const RfCtx *context, const SubExpr *expr, size_t tries) {
    ChainItem c;
    c.kind = chain_item_kind_from_ast(context, expr->expr, expr->is_method_call_receiver, &c.span);
    c.tries = tries;
    return c;
}

static ChainItem chain_item_comment(Span span, StrView comment, CommentPosition pos) {
    ChainItem c;
    c.kind = chain_item_kind_default();
    c.kind.tag = CIK_COMMENT;
    c.kind.comment = comment;
    c.kind.pos = pos;
    c.tries = 0;
    c.span = span;
    return c;
}

static bool chain_item_is_comment(const ChainItem *c) { return c->kind.tag == CIK_COMMENT; }

// ChainItem::rewrite_method_call
static RfResult rewrite_method_call(const Ident *method_name, const GenericArgRefVec *types, const ExprPtrVec *args,
                                    Span span, const RfCtx *context, RfShape shape) {
    StrView type_str = SV_LIT("");
    if (types->len != 0) {
        StrViewVec type_list = {NULL, 0, 0};
        for (size_t i = 0; i < types->len; i++) {
            RfResult r = rf_rewrite_generic_arg(context, types->items[i], shape);
            if (!r.ok) return r;
            rf_push(&type_list, r.v);
        }
        type_str = rf_concat3(SV_LIT("::<"), rf_join(&type_list, SV_LIT(", ")), SV_LIT(">"));
    }
    StrView callee_str = rf_concat3(SV_LIT("."), rf_rewrite_ident(context, method_name), type_str);
    return rf_rewrite_call(context, callee_str, args, span, shape);
}

// impl Rewrite for ChainItem
static RfResult chain_item_rewrite(const ChainItem *self, const RfCtx *context, RfShape shape_in) {
    RfOptShape shape_o = rf_shape_sub_width(shape_in, self->tries);
    if (!shape_o.has) return rf_err(rf_shape_exceeds(shape_in, self->span));
    RfShape shape = shape_o.v;
    StrView rewrite = SV_LIT("");
    const ChainItemKind *kind = &self->kind;
    switch (kind->tag) {
    case CIK_PARENT: {
        RfResult r = kind->parens ? rf_rewrite_paren(context, kind->expr, shape, kind->expr->span)
                                  : rf_rewrite_expr(context, kind->expr, shape);
        if (!r.ok) return r;
        rewrite = r.v;
        break;
    }
    case CIK_METHOD_CALL: {
        RfResult r = rewrite_method_call(&kind->segment->ident, &kind->types, kind->args, self->span, context, shape);
        if (!r.ok) return r;
        rewrite = r.v;
        break;
    }
    case CIK_STRUCT_FIELD: rewrite = rf_concat(SV_LIT("."), rf_rewrite_ident(context, &kind->ident)); break;
    case CIK_TUPLE_FIELD:
        rewrite = rf_concat((kind->nested && rf_config_style_edition(context->config) <= RF_STYLE_2021) ? SV_LIT(" .")
                                                                                                        : SV_LIT("."),
                            rf_rewrite_ident(context, &kind->ident));
        break;
    case CIK_AWAIT: rewrite = SV_LIT(".await"); break;
    case CIK_USE: rewrite = SV_LIT(".use"); break;
    case CIK_YIELD: rewrite = SV_LIT(".yield"); break;
    case CIK_COMMENT: {
        RfResult r = rf_rewrite_comment(kind->comment, false, shape, context->config);
        if (!r.ok) return r;
        rewrite = r.v;
        break;
    }
    }
    return rf_ok(rf_concat(rewrite, rf_repeat(SV_LIT("?"), self->tries)));
}

static RfResult format_chain_item(const ChainItem *item, const RfCtx *context, RfShape rewrite_shape,
                                  bool allow_overflow) {
    if (allow_overflow) {
        RfResult r = chain_item_rewrite(item, context, rewrite_shape);
        if (r.ok) return r;
        return rf_unknown_error(format_overflow_style(item->span, context));
    }
    return chain_item_rewrite(item, context, rewrite_shape);
}

/// Removes try operators (`?`s) that appear in the given string. If removing
/// them leaves an empty line, remove that line as well unless it is the first
/// line (we need the first newline for detecting pre/post comment).
typedef struct {
    StrView source;
    RfClassifiedCharVec chars;
} TrimTriesCtx;

static RustFormatChainChar trim_tries_at(const void *opaque, size_t index) {
    const TrimTriesCtx *c = opaque;
    const RfClassifiedChar *ch = &c->chars.items[index];
    RustFormatChainChar r;
    r.text = sv_make(c->source.ptr + ch->pos, ch->len);
    r.value = ch->ch;
    r.normal = ch->kind == RF_FCCK_NORMAL;
    return r;
}

static StrView trim_tries(StrView s) {
    TrimTriesCtx state;
    state.source = s;
    state.chars = rf_char_classes(s);
    Str out = STR_INIT;
    rust_format_chain_trim_tries(&out, state.chars.len, trim_tries_at, &state);
    return rf_take_str(&out);
}

/// Whether a method call's receiver needs parenthesis, like
/// `|| .. .method();`, `|| 1.. .method();`, `1. .method();`.
static bool should_add_parens(const Expr *expr, const RfCtx *context) {
    switch (expr->kind) {
    case RUST_AST_EXPR_Lit: return rf_lit_ends_in_dot(&expr->lit, context);
    case RUST_AST_EXPR_Closure: {
        const Expr *body = expr->closure->body;
        switch (body->kind) {
        case RUST_AST_EXPR_Range: return body->limits == RUST_RANGE_HalfOpen;
        case RUST_AST_EXPR_Lit: return rf_lit_ends_in_dot(&body->lit, context);
        default: return false;
        }
    }
    default: return false;
    }
}

typedef struct {
    ChainItem parent;
    ChainItemVec children;
} Chain;

static bool is_tries(StrView s) { return rust_format_chain_only_tries(s); }

static void handle_post_comment(Span post_comment_span, StrView post_comment_snippet, uint32_t *prev_span_end,
                                ChainItemVec *children) {
    if (!rust_format_chain_maybe_post_comment(post_comment_snippet)) return;
    StrView trimmed_snippet = trim_tries(post_comment_snippet);
    if (rust_format_chain_post_comment(trimmed_snippet)) {
        rf_push(children, chain_item_comment(post_comment_span, rf_trim(trimmed_snippet), COMMENT_POS_BACK));
        *prev_span_end = post_comment_span.hi;
    }
}

// Returns a Vec of the prefixes of the chain.
// E.g., for input `a.b.c` we return [`a.b.c`, `a.b`, 'a']
static RustFormatExprView subexpr_inspect(const void *opaque) {
    const Expr *e = opaque;
    RustFormatExprView v;
    v.lhs = e->lhs;
    v.rhs = NULL;
    v.closure_body = NULL;
    v.kind = (RustAstExprKind)e->kind;
    v.prefix_yield = e->yield_kind != YieldKind_Postfix;
    return v;
}

static void subexpr_append(void *opaque, const void *node, bool receiver) {
    SubExpr s = {(const Expr *)node, receiver};
    rf_push((SubExprVec *)opaque, s);
}

static SubExprVec make_subexpr_list(const Expr *expr) {
    SubExprVec subexprs = {NULL, 0, 0};
    rust_format_chain_prefixes(expr, subexpr_inspect, subexpr_append, &subexprs);
    return subexprs;
}

static Chain chain_from_ast(const Expr *expr, const RfCtx *context) {
    SubExprVec subexpr_list = make_subexpr_list(expr);

    // Un-parse the expression tree into ChainItems
    ChainItemVec rev_children = {NULL, 0, 0};
    size_t sub_tries = 0;
    for (size_t k = 0; k < subexpr_list.len; k++) {
        const SubExpr *subexpr = &subexpr_list.items[k];
        if (subexpr->expr->kind == RUST_AST_EXPR_Try) {
            sub_tries += 1;
        } else {
            rf_push(&rev_children, chain_item_make(context, subexpr, sub_tries));
            sub_tries = 0;
        }
    }

    if (rev_children.len == 0) rf_panic("chain without a parent", expr->span.lo);
    ChainItem parent = rev_children.items[rev_children.len - 1];
    rev_children.len--;
    ChainItemVec children = {NULL, 0, 0};
    uint32_t prev_span_end = parent.span.hi;
    // iter = rev_children.into_iter().rev().peekable()
    size_t i = rev_children.len;
    if (i > 0) {
        const ChainItem *first_chain_item = &rev_children.items[i - 1];
        Span comment_span = rf_mk_sp(prev_span_end, first_chain_item->span.lo);
        StrView comment_snippet = rf_ctx_snippet(context, comment_span);
        if (!is_tries(rf_trim(comment_snippet)))
            handle_post_comment(comment_span, comment_snippet, &prev_span_end, &children);
    }
    while (i > 0) {
        ChainItem chain_item = rev_children.items[i - 1];
        i--;
        StrView comment_snippet = rf_ctx_snippet(context, chain_item.span);
        // FIXME: Figure out the way to get a correct span when converting `try!` to `?`.
        // (use_try_shorthand is false: non-default config: use_try_shorthand)
        bool handle_comment = !is_tries(rf_trim(comment_snippet));

        // Pre-comment
        if (handle_comment) {
            Span pre_comment_span = rf_mk_sp(prev_span_end, chain_item.span.lo);
            StrView pre_comment_snippet = trim_tries(rf_ctx_snippet(context, pre_comment_span));
            RfOpt pre_comment = rf_extract_pre_comment(pre_comment_snippet).comment;
            if (pre_comment.has && pre_comment.v.len != 0)
                rf_push(&children, chain_item_comment(pre_comment_span, pre_comment.v, COMMENT_POS_TOP));
        }

        prev_span_end = chain_item.span.hi;
        rf_push(&children, chain_item);

        // Post-comment
        if (!handle_comment || i == 0) continue;

        uint32_t next_lo = rev_children.items[i - 1].span.lo;
        Span post_comment_span = rf_mk_sp(prev_span_end, next_lo);
        StrView post_comment_snippet = rf_ctx_snippet(context, post_comment_span);
        handle_post_comment(post_comment_span, post_comment_snippet, &prev_span_end, &children);
    }

    Chain c;
    c.parent = parent;
    c.children = children;
    return c;
}

// ChainFormatterShared + ChainFormatterBlock (the only formatter with the
// default indent_style = Block), merged into one struct.
typedef struct {
    // The current working set of child items: chain.children[child_start..].
    const ChainItemVec *all_children;
    size_t child_start;
    // The current rewrites of items (includes trailing `?`s, but not any way to
    // connect the rewrites together).
    StrViewVec rewrites;
    // Whether the chain can fit on one line.
    bool fits_single_line;
    // The number of children in the chain (not the current working set's size).
    size_t child_count;
    // Whether elements are allowed to overflow past the max_width limit
    bool allow_overflow;
    bool root_ends_with_block;
} ChainFormatterBlock;

static void formatter_init(ChainFormatterBlock *f, const Chain *chain) {
    f->all_children = &chain->children;
    f->child_start = 0;
    f->rewrites.items = NULL;
    f->rewrites.len = 0;
    f->rewrites.cap = 0;
    f->fits_single_line = false;
    f->child_count = chain->children.len;
    f->allow_overflow = false;
    f->root_ends_with_block = false;
}

static size_t f_n_children(const ChainFormatterBlock *f) { return f->all_children->len - f->child_start; }
static const ChainItem *f_child(const ChainFormatterBlock *f, size_t k) {
    return &f->all_children->items[f->child_start + k];
}
static bool f_children_empty(const ChainFormatterBlock *f) { return f_n_children(f) == 0; }

// ChainFormatterShared::pure_root
static RfOpt f_pure_root(ChainFormatterBlock *f) {
    if (f_children_empty(f)) {
        if (f->rewrites.len != 1) rf_panic("pure_root: rewrites.len() != 1", 0);
        StrView r = f->rewrites.items[f->rewrites.len - 1];
        f->rewrites.len--;
        return rf_some(r);
    }
    return rf_none();
}

typedef struct {
    const ChainFormatterBlock *formatter;
    const RfCtx *rewrite;
} RootContext;

static bool root_child_comment(const void *opaque, size_t i) {
    return chain_item_is_comment(f_child(((const RootContext *)opaque)->formatter, i));
}

static bool root_child_rewrite(void *opaque, size_t i, RustFormatShape cs, Str *out) {
    RootContext *c = opaque;
    RfResult rewrite = chain_item_rewrite(f_child(c->formatter, i), c->rewrite, rf_shape_from_c(cs));
    if (!rewrite.ok) return false;
    str_append(out, rewrite.v);
    return true;
}

// ChainFormatterBlock::format_root
static UnitResult f_format_root(ChainFormatterBlock *f, const ChainItem *parent, const RfCtx *context, RfShape shape) {
    RfResult rr = chain_item_rewrite(parent, context, shape);
    if (!rr.ok) return unit_err(rr.err);
    StrView root_rewrite = rr.v;

    f->root_ends_with_block = is_block_like(&parent->kind, context, root_rewrite);
    RootContext state = {f, context};
    RustFormatShape root_shape = c_shape(shape);
    Str root = STR_INIT;
    str_append(&root, root_rewrite);
    size_t consumed;
    bool valid = rust_format_chain_extend_root(&root, f_n_children(f), root_shape, rf_config_tab_spaces(context->config),
                                               root_child_comment, root_child_rewrite, &state, &consumed,
                                               &f->root_ends_with_block);
    if (!valid) {
        str_free(&root);
        return unit_err(rf_shape_exceeds(shape, f_child(f, consumed)->span));
    }
    f->child_start += consumed;
    rf_push(&f->rewrites, rf_take_str(&root));
    return unit_ok();
}

// ChainFormatterBlock::child_shape
static RfShape f_child_shape(const ChainFormatterBlock *f, const RfCtx *context, RfShape shape) {
    bool block_end = f->root_ends_with_block;
    return get_block_child_shape(block_end, context, shape);
}

// ChainFormatterShared::format_children
static UnitResult f_format_children(ChainFormatterBlock *f, const RfCtx *context, RfShape child_shape_) {
    for (size_t k = 0; k + 1 < f_n_children(f); k++) {
        RfResult rewrite = format_chain_item(f_child(f, k), context, child_shape_, f->allow_overflow);
        if (!rewrite.ok) return unit_err(rewrite.err);
        rf_push(&f->rewrites, rewrite.v);
    }
    return unit_ok();
}

typedef struct {
    const ChainFormatterBlock *formatter;
    const ChainItem *last;
    const RfCtx *rewrite;
    UnitResult failure;
} LastContext;

static StrView last_text(const void *opaque, size_t index) {
    const LastContext *c = opaque;
    return present(c->formatter->rewrites.items[index]);
}

static bool last_comment(const void *opaque, size_t index) {
    return chain_item_is_comment(f_child(((const LastContext *)opaque)->formatter, index));
}

static bool last_rewrite(void *opaque, RustFormatShape cs, StrView *out) {
    LastContext *c = opaque;
    RfResult text = chain_item_rewrite(c->last, c->rewrite, rf_shape_from_c(cs));
    if (!text.ok) {
        c->failure = unit_err(text.err);
        return false;
    }
    *out = present(text.v);
    return true;
}

// ChainFormatterShared::format_last_child (ChainFormatterBlock passes may_extend = true).
//
// Rewrite the last child. The last child of a chain requires special treatment. We need to
// know whether 'overflowing' the last child make a better formatting.
static UnitResult f_format_last_child(ChainFormatterBlock *f, bool may_extend, const RfCtx *context, RfShape shape,
                                      RfShape child_shape_) {
    if (f_children_empty(f)) return unit_err(rf_error_unknown());
    const ChainItem *last = f_child(f, f_n_children(f) - 1);
    LastContext state = {f, last, context, unit_ok()};
    static const RustFormatChainLastOps ops = {last_text, last_comment, last_rewrite};
    RustFormatChainLast input;
    input.outer = c_shape(shape);
    input.child = c_shape(child_shape_);
    input.total_children = f->child_count;
    input.children = f_n_children(f);
    input.rewrites = f->rewrites.len;
    input.tries = last->tries;
    input.chain_width = rf_config_chain_width(context->config);
    input.rhs_overhead = rf_shape_rhs_overhead(shape, context->config);
    input.may_extend = may_extend;
    StrView result = sv_make(NULL, 0);
    switch (rust_format_chain_last(input, &ops, &state, &result, &f->fits_single_line)) {
    case RUST_CHAIN_LAST_OUTER_WIDTH: return unit_err(rf_shape_exceeds(shape, last->span));
    case RUST_CHAIN_LAST_CHILD_WIDTH: return unit_err(rf_shape_exceeds(child_shape_, last->span));
    case RUST_CHAIN_LAST_REWRITE: return state.failure;
    default: rf_push(&f->rewrites, present(result)); break;
    }
    return unit_ok();
}

static StrView join_text(const void *opaque, size_t index) {
    return present(((const ChainFormatterBlock *)opaque)->rewrites.items[index]);
}

static bool join_back_comment(const void *opaque, size_t index) {
    const ChainItem *item = f_child((const ChainFormatterBlock *)opaque, index);
    return item->kind.tag == CIK_COMMENT && item->kind.pos == COMMENT_POS_BACK;
}

// ChainFormatterShared::join_rewrites
static RfResult f_join_rewrites(const ChainFormatterBlock *f, const RfCtx *context, RfShape child_shape_) {
    StrView connector = SV_LIT("");
    if (f->fits_single_line) {
        // Yay, we can put everything on one line.
    } else {
        // Use new lines.
        if (context->force_one_line_chain) {
            if (f_children_empty(f)) return rf_err_unknown();
            return rf_err(rf_error_exceeds(child_shape_.width, f_child(f, f_n_children(f) - 1)->span));
        }
        connector = rf_shape_to_string_with_newline(child_shape_, context->config);
    }

    Str out = STR_INIT;
    rust_format_chain_join(&out, f->rewrites.len, f_n_children(f), connector, f->fits_single_line, join_text,
                           join_back_comment, f);
    return rf_ok(rf_take_str(&out));
}

// impl Rewrite for Chain
static RfResult chain_rewrite(const Chain *self, const RfCtx *context, RfShape shape) {
    // indent_style is Block (non-default config: indent_style = Visual uses ChainFormatterVisual).
    ChainFormatterBlock formatter;
    formatter_init(&formatter, self);

    UnitResult e = f_format_root(&formatter, &self->parent, context, shape);
    if (e.has) return rf_err(e.err);
    RfOpt result0 = f_pure_root(&formatter);
    if (result0.has)
        return rf_max_width_error(rf_wrap_str(result0.v, rf_config_max_width(context->config), shape), shape.width,
                                  self->parent.span);

    const ChainItem *first = self->children.len == 0 ? &self->parent : &self->children.items[0];
    const ChainItem *last = self->children.len == 0 ? &self->parent : &self->children.items[self->children.len - 1];
    Span children_span = rf_mk_sp(first->span.lo, last->span.hi);
    Span full_span = span_with_hi(self->parent.span, children_span.hi);

    // Decide how to layout the rest of the chain.
    RfShape child_shape = f_child_shape(&formatter, context, shape);

    e = f_format_children(&formatter, context, child_shape);
    if (e.has) return rf_err(e.err);
    e = f_format_last_child(&formatter, true, context, shape, child_shape);
    if (e.has) return rf_err(e.err);

    RfResult result = f_join_rewrites(&formatter, context, child_shape);
    if (!result.ok) return result;
    return rf_max_width_error(rf_wrap_str(result.v, rf_config_max_width(context->config), shape), shape.width,
                              full_span);
}

RfResult rf_rewrite_chain(const Expr *expr, const RfCtx *context, RfShape shape) {
    Chain chain = chain_from_ast(expr, context);

    // If this is just an expression with some `?`s, then format it trivially and
    // return early.
    if (chain.children.len == 0) return chain_item_rewrite(&chain.parent, context, shape);

    return chain_rewrite(&chain, context, shape);
}
