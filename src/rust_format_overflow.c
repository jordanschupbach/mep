// rust_format_overflow.c -- rustfmt's overflow.rs (and the RwNode dispatch)
// Ported from rustfmt (rust-lang/rust 1.97.1 src/tools/rustfmt, MIT OR Apache-2.0).
// See rust_format_internal.h for the conventions.
#include "rust_format_internal.h"
#include "rust_format_overflow_core.h"

// ===========================================================================
// RwNode: the `R: Rewrite + Spanned` dispatch.

RfResult rf_rewrite_rw(const RfCtx *ctx, const RfRwNode *n, RfShape shape) {
    switch (n->kind) {
    case RF_RW_NONE: rf_panic("rewrite_result: empty RwNode", 0);
    case RF_RW_EXPR: return rf_rewrite_expr(ctx, (const Expr *)n->p, shape);
    case RF_RW_GENERIC_PARAM: return rf_rewrite_generic_param(ctx, (const GenericParam *)n->p, shape);
    case RF_RW_MACRO_ARG: return rf_rewrite_macro_arg(ctx, (const RfMacroArg *)n->p, shape);
    case RF_RW_META_ITEM_INNER: return rf_rewrite_meta_item_inner(ctx, (const RfMetaItemInner *)n->p, shape);
    case RF_RW_SEGMENT_PARAM: return rf_rewrite_segment_param(ctx, (const RfSegmentParam *)n->p, shape);
    case RF_RW_FIELD_DEF: return rf_rewrite_field_def(ctx, (const FieldDef *)n->p, shape);
    case RF_RW_TUPLE_PAT_FIELD: return rf_rewrite_tuple_pat_field(ctx, (const RfTuplePatField *)n->p, shape);
    case RF_RW_TY: return rf_rewrite_ty(ctx, (const Ty *)n->p, shape);
    case RF_RW_PAT: return rf_rewrite_pat(ctx, (const Pat *)n->p, shape);
    case RF_RW_PRECISE_CAPTURING_ARG:
        return rf_rewrite_precise_capturing_arg(ctx, (const PreciseCapturingArg *)n->p, shape);
    case RF_RW_GENERIC_BOUNDS: return rf_rewrite_generic_bounds(ctx, (const GenericBounds *)n->p, shape);
    case RF_RW_GENERIC_BOUND: return rf_rewrite_generic_bound(ctx, (const GenericBound *)n->p, shape);
    case RF_RW_LIFETIME: return rf_rewrite_lifetime(ctx, (const Lifetime *)n->p, shape);
    case RF_RW_ANON_CONST: return rf_rewrite_anon_const(ctx, (const AnonConst *)n->p, shape);
    case RF_RW_PATH: rf_panic("rewrite_result: rustfmt has no Rewrite for ast::Path (use TraitRef)", 0);
    case RF_RW_USE_TREE: rf_panic("rewrite_result: UseTree is rewritten by imports.rs, not through RwNode", 0);
    case RF_RW_RANGE_OPERAND: return rf_rewrite_range_operand(ctx, (const RfRangeOperand *)n->p, shape);
    case RF_RW_FN_RET_TY: return rf_rewrite_fn_ret_ty(ctx, (const FnRetTy *)n->p, shape);
    case RF_RW_TY_PAT: return rf_rewrite_ty_pat(ctx, (const TyPat *)n->p, shape);
    case RF_RW_TRAIT_REF: return rf_rewrite_trait_ref(ctx, (const Path *)n->p, shape);
    case RF_RW_POLY_TRAIT_REF: return rf_rewrite_poly_trait_ref(ctx, (const PolyTraitRef *)n->p, shape);
    case RF_RW_OPAQUE:
        if (!n->opaque_rewrite) rf_panic("rewrite_result: Opaque RwNode without a rewrite", 0);
        return n->opaque_rewrite(n->opaque_env, ctx, shape);
    }
    rf_panic("rewrite_result: bad RwNode kind", 0);
}

Span rf_spanned_rw(const RfRwNode *n) {
    switch (n->kind) {
    case RF_RW_NONE: rf_panic("spanned: empty RwNode", 0);
    case RF_RW_EXPR: return rf_spanned_expr((const Expr *)n->p);
    case RF_RW_GENERIC_PARAM: return rf_spanned_generic_param((const GenericParam *)n->p);
    case RF_RW_MACRO_ARG: return rf_spanned_macro_arg((const RfMacroArg *)n->p);
    case RF_RW_META_ITEM_INNER: return rf_spanned_meta_item_inner((const RfMetaItemInner *)n->p);
    case RF_RW_SEGMENT_PARAM: return rf_spanned_segment_param((const RfSegmentParam *)n->p);
    case RF_RW_FIELD_DEF: return rf_spanned_field_def((const FieldDef *)n->p);
    case RF_RW_TUPLE_PAT_FIELD: return rf_spanned_tuple_pat_field((const RfTuplePatField *)n->p);
    case RF_RW_TY: return rf_spanned_ty((const Ty *)n->p);
    case RF_RW_PAT: return rf_spanned_pat((const Pat *)n->p);
    case RF_RW_PRECISE_CAPTURING_ARG: return rf_spanned_precise_capturing_arg((const PreciseCapturingArg *)n->p);
    case RF_RW_GENERIC_BOUND: return rf_spanned_generic_bound((const GenericBound *)n->p);
    case RF_RW_LIFETIME: return ((const Lifetime *)n->p)->ident.span;
    case RF_RW_ANON_CONST: return rf_spanned_expr(((const AnonConst *)n->p)->value);
    case RF_RW_PATH: return ((const Path *)n->p)->span;
    case RF_RW_USE_TREE: return ((const UseTree *)n->p)->span;
    case RF_RW_RANGE_OPERAND: return rf_spanned_range_operand((const RfRangeOperand *)n->p);
    case RF_RW_FN_RET_TY: return rf_spanned_fn_ret_ty((const FnRetTy *)n->p);
    case RF_RW_TY_PAT: return ((const TyPat *)n->p)->span;
    case RF_RW_TRAIT_REF: return ((const Path *)n->p)->span;
    case RF_RW_POLY_TRAIT_REF: return ((const PolyTraitRef *)n->p)->span;
    case RF_RW_GENERIC_BOUNDS:
    case RF_RW_OPAQUE: return n->span_override;
    }
    rf_panic("spanned: bad RwNode kind", 0);
}

// ===========================================================================
// overflow.rs

static const RfMacroArg *as_macro_arg(const RfOverflowableItem *it) { return (const RfMacroArg *)it->p; }

// OverflowableItem::has_attrs
static bool overflowable_has_attrs(const RfOverflowableItem *it) {
    switch (it->kind) {
    case RF_RW_EXPR: return ((const Expr *)it->p)->attrs.len != 0;
    case RF_RW_GENERIC_PARAM: return ((const GenericParam *)it->p)->attrs.len != 0;
    case RF_RW_FIELD_DEF: return ((const FieldDef *)it->p)->attrs.len != 0;
    case RF_RW_MACRO_ARG: {
        const RfMacroArg *m = as_macro_arg(it);
        if (m->kind == RF_MACRO_ARG_EXPR) return m->expr->attrs.len != 0;
        if (m->kind == RF_MACRO_ARG_ITEM) return m->item->attrs.len != 0;
        return false;
    }
    default: return false;
    }
}

// OverflowableItem::special_cases: base cases chained with the additional ones.
static RfOptSize find_special_case(const RfOverflowableItem *it, const RfConfig *config, StrView callee) {
    size_t before;
    if (!rust_format_overflow_special(callee, it->kind == RF_RW_MACRO_ARG, it->kind == RF_RW_META_ITEM_INNER,
                                      rf_config_style_edition(config) >= RF_STYLE_2024, &before)) {
        return rf_none_size();
    }
    return rf_some_size(before);
}

static RfRwNodeVec sub_items(const RfRwNodeVec *v, size_t b, size_t e) {
    RfRwNodeVec r;
    r.items = v->items + b;
    r.len = e - b;
    r.cap = e - b;
    return r;
}

bool rf_overflowable_is_simple(const RfOverflowableItem *it) {
    switch (it->kind) {
    case RF_RW_EXPR: return rf_is_simple_expr((const Expr *)it->p);
    case RF_RW_MACRO_ARG: {
        const RfMacroArg *m = as_macro_arg(it);
        if (m->kind == RF_MACRO_ARG_KEYWORD) return true;
        if (m->kind == RF_MACRO_ARG_EXPR) return rf_is_simple_expr(m->expr);
        return false;
    }
    case RF_RW_META_ITEM_INNER: {
        const RfMetaItemInner *mi = (const RfMetaItemInner *)it->p;
        if (mi->is_lit) return true;
        return mi->mi->kind == RF_META_WORD;
    }
    // FIXME: Why don't we consider `SegmentParam` to be simple?
    // FIXME: If we also fix `SegmentParam`, then we should apply the same
    // heuristic to `PreciseCapturingArg`.
    default: return false;
    }
}

bool rf_overflowable_is_expr(const RfOverflowableItem *it) {
    return it->kind == RF_RW_EXPR || (it->kind == RF_RW_MACRO_ARG && as_macro_arg(it)->kind == RF_MACRO_ARG_EXPR);
}

bool rf_overflowable_is_nested_call(const RfOverflowableItem *it) {
    if (it->kind == RF_RW_EXPR) return rf_is_nested_call((const Expr *)it->p);
    if (it->kind == RF_RW_MACRO_ARG && as_macro_arg(it)->kind == RF_MACRO_ARG_EXPR) {
        return rf_is_nested_call(as_macro_arg(it)->expr);
    }
    return false;
}

const Expr *rf_overflowable_to_expr(const RfOverflowableItem *it) {
    if (it->kind == RF_RW_EXPR) return (const Expr *)it->p;
    if (it->kind == RF_RW_MACRO_ARG && as_macro_arg(it)->kind == RF_MACRO_ARG_EXPR) return as_macro_arg(it)->expr;
    return NULL;
}

bool rf_overflowable_can_be_overflowed(const RfOverflowableItem *it, const RfCtx *ctx, size_t len) {
    switch (it->kind) {
    case RF_RW_EXPR: return rf_can_be_overflowed_expr(ctx, (const Expr *)it->p, len);
    case RF_RW_MACRO_ARG: {
        const RfMacroArg *m = as_macro_arg(it);
        switch (m->kind) {
        case RF_MACRO_ARG_EXPR: return rf_can_be_overflowed_expr(ctx, m->expr, len);
        case RF_MACRO_ARG_TY: return rf_can_be_overflowed_type(ctx, m->ty, len);
        case RF_MACRO_ARG_PAT: return false;
        case RF_MACRO_ARG_ITEM: return len == 1;
        case RF_MACRO_ARG_KEYWORD: return false;
        }
        return false;
    }
    case RF_RW_META_ITEM_INNER:
        if (len == 1) return !((const RfMetaItemInner *)it->p)->is_lit;
        return false;
    case RF_RW_SEGMENT_PARAM: {
        const RfSegmentParam *sp = (const RfSegmentParam *)it->p;
        if (sp->kind == RF_SEGMENT_PARAM_TYPE) return rf_can_be_overflowed_type(ctx, sp->ty, len);
        return false;
    }
    case RF_RW_TUPLE_PAT_FIELD: return rf_can_be_overflowed_pat(ctx, (const RfTuplePatField *)it->p, len);
    case RF_RW_TY: return rf_can_be_overflowed_type(ctx, (const Ty *)it->p, len);
    default: return false;
    }
}

static bool can_be_overflowed(const RfCtx *ctx, const RfRwNodeVec *items) {
    if (items->len == 0) return false;
    return rf_overflowable_can_be_overflowed(&items->items[items->len - 1], ctx, items->len);
}

// A present string must have a non-NULL pointer (the C cores test .ptr for presence).
static StrView present(StrView s) { return s.ptr ? s : sv_make("", 0); }

// ListItem::inner_as_ref as the C++ saw it: a null view when the item failed.
static StrView inner_text(const RfListItem *it) { return it->item.ok ? present(it->item.v) : sv_make(NULL, 0); }

static StrView overflow_item_text(const void *opaque, size_t index) {
    const RfListItemVec *items = opaque;
    return inner_text(&items->items[index]);
}

static RfOptShape last_item_shape(const RfRwNodeVec *lists, const RfListItemVec *items, RfShape shape,
                                  size_t args_max_width) {
    if (items->len == 1 && lists->len == 0) return rf_none_shape();
    bool single_nested = items->len == 1 && rf_overflowable_is_nested_call(&lists->items[0]);
    RustFormatShape attempt = {shape.width, {shape.indent.block_indent, shape.indent.alignment}, shape.offset};
    if (!rust_format_overflow_last_shape(&attempt, items->len, single_nested, args_max_width, overflow_item_text,
                                         items))
        return rf_none_shape();
    RfShape r = {attempt.width, shape.indent, attempt.offset};
    return rf_some_shape(r);
}

typedef struct {
    const RfCtx *context;
    const RfRwNodeVec *items;
    StrView ident;
    StrView prefix;
    StrView suffix;
    RfShape one_line_shape;
    RfShape nested_shape;
    Span span;
    size_t item_max_width;
    size_t one_line_width;
    RfOptSeparatorTactic force_separator_tactic;
    bool has_custom_delims;
    StrView custom_open;
    StrView custom_close;
} OvContext;

static RfShape project_shape(RustFormatShape s) {
    RfShape r = {s.width, rf_indent_new(s.indent.block, s.indent.alignment), s.offset};
    return r;
}

static void ov_init(OvContext *c, const RfCtx *ctx, const RfRwNodeVec *items, StrView ident, RfShape shape, Span span,
                    StrView prefix, StrView suffix, size_t item_max_width, RfOptSeparatorTactic force_separator_tactic,
                    bool has_custom_delims) {
    c->context = ctx;
    c->items = items;
    c->ident = ident;
    c->prefix = prefix;
    c->suffix = suffix;
    c->span = span;
    c->item_max_width = item_max_width;
    c->force_separator_tactic = force_separator_tactic;
    c->has_custom_delims = has_custom_delims;
    c->custom_open = SV_LIT("[");
    c->custom_close = SV_LIT("]");
    RustFormatShape source = {shape.width, {shape.indent.block_indent, shape.indent.alignment}, shape.offset};
    RustFormatOverflowShapes computed =
        rust_format_overflow_shapes(source, ident, rf_config_tab_spaces(ctx->config), rf_config_max_width(ctx->config));
    c->one_line_width = computed.width;
    c->one_line_shape = project_shape(computed.single);
    c->nested_shape = project_shape(computed.nested);
}

static const RfOverflowableItem *ov_last_item(const OvContext *c) {
    return c->items->len == 0 ? NULL : &c->items->items[c->items->len - 1];
}

static Span ov_items_span(const OvContext *c) {
    uint32_t span_lo = rf_sp_span_after(c->context->snippet_provider, c->span, c->prefix);
    return rf_mk_sp(span_lo, c->span.hi);
}

static RfOpt ov_rewrite_last_item_with_overflow(const OvContext *c, RfListItem *last_list_item, RfShape shape) {
    const RfOverflowableItem *last = ov_last_item(c);
    if (!last) return rf_none();
    RfOpt rewrite;
    if (last->kind == RF_RW_EXPR) {
        const Expr *expr = (const Expr *)last->p;
        switch (expr->kind) {
        // When overflowing the closure which consists of a single control flow
        // expression, force to use block if its condition uses multi line.
        case RUST_AST_EXPR_Closure:
            // If the argument consists of multiple closures, we do not overflow
            // the last closure.
            if (rf_args_have_many_closure(c->items)) {
                rewrite = rf_none();
            } else {
                rewrite = rf_opt(rf_rewrite_last_closure(c->context, expr, shape));
            }
            break;

        // When overflowing the expressions which consists of a control flow
        // expression, avoid condition to use multi line.
        case RUST_AST_EXPR_If:
        case RUST_AST_EXPR_ForLoop:
        case RUST_AST_EXPR_Loop:
        case RUST_AST_EXPR_While:
        case RUST_AST_EXPR_Match: {
            RfOpt cond = rf_rewrite_cond(c->context, expr, shape);
            bool multi_line = cond.has && rf_contains_char(cond.v, '\n');
            if (multi_line) {
                rewrite = rf_none();
            } else {
                rewrite = rf_rewrite_opt_rw(c->context, last, shape);
            }
            break;
        }

        default: rewrite = rf_rewrite_opt_rw(c->context, last, shape); break;
        }
    } else {
        rewrite = rf_rewrite_opt_rw(c->context, last, shape);
    }

    if (rewrite.has) {
        // splitn(2, *).next().unwrap() is always safe.
        size_t nl = sv_find_char(rewrite.v, '\n', 0);
        last_list_item->item = rf_ok(nl == SV_NPOS ? rewrite.v : sv_make(rewrite.v.ptr, nl));
        return rewrite;
    }
    return rf_none();
}

typedef struct {
    const OvContext *call;
    const RfListItemVec *list;
} TacticContext;

static RustFormatListMeasure tactic_measure(const void *opaque, size_t index) {
    const TacticContext *c = opaque;
    const RfListItem *arg = &c->list->items[index];
    RustFormatListMeasure m;
    m.text = inner_text(arg);
    m.pre_comment = arg->pre_comment.has ? present(arg->pre_comment.v) : sv_make(NULL, 0);
    m.post_comment = arg->post_comment.has ? present(arg->post_comment.v) : sv_make(NULL, 0);
    return m;
}

static bool tactic_special(const void *opaque, size_t *before, bool *simple) {
    const OvContext *c = ((const TacticContext *)opaque)->call;
    RfArgsOffset result = rf_maybe_get_args_offset(c->ident, c->items, c->context->config);
    if (!result.has) return false;
    *simple = result.all_simple;
    *before = result.num_args_before;
    return true;
}

static bool tactic_simple(const void *opaque) {
    return rf_is_every_expr_simple(((const TacticContext *)opaque)->call->items);
}

static RfDefinitiveListTactic ov_default_tactic(const OvContext *c, const RfListItemVec *list_items) {
    TacticContext state = {c, list_items};
    static const RustFormatOverflowTacticOps ops = {tactic_measure, tactic_special, tactic_simple};
    size_t special = 0;
    uint8_t kind = rust_format_overflow_tactic(list_items->len, c->item_max_width, c->one_line_width,
                                               c->nested_shape.width,
                                               rf_config_short_array_element_width_threshold(c->context->config), &ops,
                                               &state, &special);
    RfDefinitiveListTactic t = {(RfDefinitiveListTacticKind)kind, special};
    return t;
}

static RfDefinitiveListTactic ov_try_overflow_last_item(const OvContext *c, RfListItemVec *list_items) {
    const RfCtx *context = c->context;
    const RfRwNodeVec *items = c->items;
    // 1 = "("
    bool combine_arg_with_callee = items->len == 1 && rf_overflowable_is_expr(&items->items[0]) &&
                                   !overflowable_has_attrs(&items->items[0]) &&
                                   c->ident.len < rf_config_tab_spaces(context->config);
    bool overflow_last = combine_arg_with_callee || can_be_overflowed(context, items);

    // Replace the last item with its first line to see if it fits with
    // first arguments.
    RfOpt placeholder = rf_none();
    if (overflow_last) {
        bool original = context->force_one_line_chain;
        const RfOverflowableItem *last = ov_last_item(c);
        if (last && last->kind == RF_RW_EXPR && !combine_arg_with_callee && rf_is_method_call((const Expr *)last->p)) {
            rf_ctx_mut(context)->force_one_line_chain = true;
        } else if (last && last->kind == RF_RW_MACRO_ARG && as_macro_arg(last)->kind == RF_MACRO_ARG_EXPR &&
                   !combine_arg_with_callee && rf_is_method_call(as_macro_arg(last)->expr) &&
                   rf_config_style_edition(context->config) >= RF_STYLE_2024) {
            rf_ctx_mut(context)->force_one_line_chain = true;
        }
        RfOptShape arg_shape = last_item_shape(items, list_items, c->one_line_shape, c->item_max_width);
        RfOpt result = rf_none();
        if (arg_shape.has)
            result = ov_rewrite_last_item_with_overflow(c, &list_items->items[items->len - 1], arg_shape.v);
        placeholder = result;
        rf_ctx_mut(context)->force_one_line_chain = original;
    }

    RfDefinitiveListTactic tactic =
        rf_definitive_tactic(list_items->items, list_items->len, rf_lt_limited_horizontal_vertical(c->item_max_width),
                             RF_SEPARATOR_COMMA, c->one_line_width);

    uint8_t action =
        rust_format_overflow_last_action(items->len, rf_dlt_eq(tactic, rf_dlt(RF_DLT_HORIZONTAL)),
                                         placeholder.has ? present(placeholder.v) : sv_make(NULL, 0));
    if (action == RUST_OVERFLOW_TRY_UNBROKEN) {
        RfOpt candidate = rf_rewrite_opt_rw(context, &items->items[items->len - 1], c->nested_shape);
        if (candidate.has && !rf_contains_char(candidate.v, '\n')) {
            list_items->items[list_items->len - 1].item = rf_unknown_error(candidate);
        } else {
            list_items->items[list_items->len - 1].item = rf_ok(placeholder.v);
        }
    } else if (action == RUST_OVERFLOW_KEEP_LAST) {
        list_items->items[list_items->len - 1].item = rf_unknown_error(placeholder);
    } else if (items->len != 0) {
        list_items->items[items->len - 1].item =
            rf_unknown_error(rf_rewrite_opt_rw(context, &items->items[items->len - 1], c->nested_shape));

        tactic = ov_default_tactic(c, list_items);
    }

    return tactic;
}

static uint32_t ov_item_lo(void *env, size_t k) {
    const OvContext *c = env;
    return rf_spanned_rw(&c->items->items[k]).lo;
}

static uint32_t ov_item_hi(void *env, size_t k) {
    const OvContext *c = env;
    return rf_spanned_rw(&c->items->items[k]).hi;
}

static RfResult ov_item_string(void *env, size_t k) {
    const OvContext *c = env;
    return rf_rewrite_rw(c->context, &c->items->items[k], c->nested_shape);
}

typedef struct {
    bool ok;
    bool extendable;
    StrView items_str;
    RfRewriteError err;
} OvItemsResult;

static OvItemsResult ov_rewrite_items(OvContext *c) {
    Span items_sp = ov_items_span(c);

    RfListItemVec list_items =
        rf_itemize_list(c->context->snippet_provider, c->items->len, c->suffix, SV_LIT(","), ov_item_lo, ov_item_hi,
                        ov_item_string, c, items_sp.lo, items_sp.hi, true);

    // Try letting the last argument overflow to the next line with block
    // indentation. If its first line fits on one line with the other arguments,
    // we format the function arguments horizontally.
    RfDefinitiveListTactic tactic = ov_try_overflow_last_item(c, &list_items);
    RfSeparatorTactic trailing_separator = RF_SEP_TACTIC_VERTICAL;  // config.trailing_comma()
    if (c->force_separator_tactic.has) trailing_separator = c->force_separator_tactic.v;
    // (!use_block_indent() => Never: never with the default indent_style)
    bool ends_with_newline =
        rust_format_overflow_ends_with_newline((uint8_t)tactic.kind, rf_ctx_use_block_indent(c->context));

    RfListFormatting fmt = rf_list_formatting_new(c->nested_shape, c->context->config);
    fmt.tactic = tactic;
    fmt.trailing_separator = trailing_separator;
    fmt.ends_with_newline = ends_with_newline;

    RfResult r = rf_write_list(&list_items, &fmt);
    OvItemsResult out;
    out.ok = r.ok;
    out.err = r.err;
    out.extendable = rf_dlt_eq(tactic, rf_dlt(RF_DLT_HORIZONTAL));
    out.items_str = r.v;
    return out;
}

static StrView ov_wrap_items(const OvContext *c, StrView items_str, RfShape shape_in, bool is_extendable) {
    StrView pfx = c->has_custom_delims ? c->custom_open : c->prefix;
    StrView sfx = c->has_custom_delims ? c->custom_close : c->suffix;
    StrView inner = rf_indent_to_string_with_newline(c->nested_shape.indent, c->context->config);
    StrView outer = rf_indent_to_string_with_newline(rf_shape_block(shape_in).indent, c->context->config);
    Str out = STR_INIT;
    RustFormatOverflowCall call;
    call.callee = c->ident;
    call.open = pfx;
    call.close = sfx;
    call.items = items_str;
    call.inner_indent = inner;
    call.outer_indent = outer;
    call.width = shape_in.width;
    call.block_indent = rf_ctx_use_block_indent(c->context);
    call.modern = rf_config_style_edition(c->context->config) >= RF_STYLE_2024;
    call.in_macro = rf_ctx_inside_macro(c->context);
    call.extendable = is_extendable;
    rust_format_spell_overflow_call(&out, call);
    return rf_take_str(&out);
}

static RfResult ov_rewrite(OvContext *c, RfShape shape) {
    OvItemsResult r = ov_rewrite_items(c);
    if (!r.ok) return rf_err(r.err);

    // If we are using visual indent style and failed to format, retry with block indent.
    // (non-default config: indent_style = Visual -- need_block_indent / use_block retry)

    return rf_ok(ov_wrap_items(c, r.items_str, shape, r.extendable));
}

RfResult rf_rewrite_with_parens(const RfCtx *ctx, StrView ident, const RfRwNodeVec *items, RfShape shape, Span span,
                                size_t item_max_width, RfOptSeparatorTactic force_separator_tactic) {
    OvContext c;
    ov_init(&c, ctx, items, ident, shape, span, SV_LIT("("), SV_LIT(")"), item_max_width, force_separator_tactic,
            false);
    return ov_rewrite(&c, shape);
}

RfResult rf_rewrite_with_angle_brackets(const RfCtx *ctx, StrView ident, const RfRwNodeVec *items, RfShape shape,
                                        Span span) {
    OvContext c;
    RfOptSeparatorTactic none = {false, RF_SEP_TACTIC_NEVER};
    ov_init(&c, ctx, items, ident, shape, span, SV_LIT("<"), SV_LIT(">"), rf_config_max_width(ctx->config), none,
            false);
    return ov_rewrite(&c, shape);
}

RfResult rf_rewrite_with_square_brackets(const RfCtx *ctx, StrView name, const RfRwNodeVec *items, RfShape shape,
                                         Span span, RfOptSeparatorTactic force_separator_tactic,
                                         RfOptDelimiter delim_token) {
    StrView lhs = SV_LIT("["), rhs = SV_LIT("]");
    if (delim_token.has && delim_token.v == RF_DELIM_PARENTHESIS) {
        lhs = SV_LIT("(");
        rhs = SV_LIT(")");
    } else if (delim_token.has && delim_token.v == RF_DELIM_BRACE) {
        lhs = SV_LIT("{");
        rhs = SV_LIT("}");
    }
    OvContext c;
    ov_init(&c, ctx, items, name, shape, span, lhs, rhs, rf_config_array_width(ctx->config), force_separator_tactic,
            true);
    return ov_rewrite(&c, shape);
}

/// In case special-case style is required, returns an offset from which we start horizontal layout.
RfArgsOffset rf_maybe_get_args_offset(StrView callee_str, const RfRwNodeVec *args, const RfConfig *config) {
    RfArgsOffset none = {false, false, 0};
    if (args->len == 0) return none;
    RfOptSize found = find_special_case(&args->items[0], config, callee_str);
    if (found.has) {
        size_t num_args_before = found.v;
        bool all_simple = false;
        if (args->len > num_args_before) {
            RfRwNodeVec a = sub_items(args, 0, num_args_before);
            RfRwNodeVec b = sub_items(args, num_args_before + 1, args->len);
            all_simple = rf_is_every_expr_simple(&a) && rf_is_every_expr_simple(&b);
        }
        RfArgsOffset r = {true, all_simple, num_args_before};
        return r;
    }
    return none;
}
