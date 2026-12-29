// rust_format_patterns.c -- rustfmt's patterns.rs
// Ported from rustfmt (rust-lang/rust 1.97.1 src/tools/rustfmt, MIT OR Apache-2.0).
// See rust_format_internal.h for the conventions.
#include "rust_format_internal.h"
#include "rust_format_pattern_core.h"

_Static_assert((int)RangeEndKind_Excluded == (int)RUST_PATTERN_RANGE_EXCLUDED, "range end");
_Static_assert((int)RangeEndKind_IncludedDotDotDot == (int)RUST_PATTERN_RANGE_DOTS, "range end");
_Static_assert((int)RangeEndKind_IncludedDotDotEq == (int)RUST_PATTERN_RANGE_INCLUDED, "range end");

// A non-NULL view (a C++ std::string's data() is never null).
static StrView present(StrView s) { return s.ptr ? s : sv_make("", 0); }

static RustFormatPatternView pattern_view(const void *opaque) {
    const Pat *pat = opaque;
    const Expr *expr = pat->kind == RUST_AST_PAT_Expr ? pat->expr : NULL;
    RustFormatPatternView v;
    v.sub = pat->sub;
    v.expr = expr;
    v.elements = pat->elems.len;
    v.path_segments = pat->path ? pat->path->segments.len : 0;
    v.offset = pat->span.lo;
    v.expr_offset = expr ? expr->span.lo : 0;
    v.kind = (RustAstPatKind)pat->kind;
    v.expr_kind = expr ? (RustAstExprKind)expr->kind : (RustAstExprKind)RUST_AST_EXPR_Err;
    v.operand_kind = expr && expr->lhs ? (RustAstExprKind)expr->lhs->kind : (RustAstExprKind)RUST_AST_EXPR_Err;
    v.negated = expr && expr->unop == RUST_AST_UN_Neg;
    return v;
}

static bool tuple_pat_field_is_dotdot(const RfTuplePatField *f) {
    if (!f->dotdot) return f->pat->kind == RUST_AST_PAT_Rest;
    return true;
}

typedef struct {
    const RfCtx *context;
    const PatFieldVec *fields;
    RfShape v_shape;
} StructPatEnv;

static uint32_t struct_pat_lo(void *env, size_t i) {
    const StructPatEnv *e = env;
    const PatField *f = &e->fields->items[i];
    return f->attrs.len == 0 ? f->span.lo : f->attrs.items[0].span.lo;
}

static uint32_t struct_pat_hi(void *env, size_t i) {
    const StructPatEnv *e = env;
    return e->fields->items[i].span.hi;
}

static RfResult struct_pat_item(void *env, size_t i) {
    const StructPatEnv *e = env;
    return rf_rewrite_pat_field(e->context, &e->fields->items[i], e->v_shape);
}

static RfResult rewrite_struct_pat(const QSelf *qself, const Path *path, const PatFieldVec *fields, bool ellipsis,
                                   Span span, const RfCtx *context, RfShape shape) {
    // 2 =  ` {`
    RfOptShape path_shape = rf_shape_sub_width(shape, 2);
    if (!path_shape.has) return rf_err(rf_shape_exceeds(shape, span));
    StrView path_str;
    RF_TRY(path_str, rf_rewrite_path(context, RF_PATH_CTX_EXPR, qself, path, path_shape.v));

    if (fields->len == 0 && !ellipsis) {
        return rf_ok(rf_concat(path_str, SV_LIT(" {}")));
    }

    StrView ellipsis_str = ellipsis ? SV_LIT(", ..") : SV_LIT("");
    StrView terminator = ellipsis ? SV_LIT("..") : SV_LIT("}");

    // 3 = ` { `, 2 = ` }`.
    RfStructLitShape shapes = rf_struct_lit_shape(shape, context, path_str.len + 3, ellipsis_str.len + 2);
    if (!shapes.has) return rf_err(rf_shape_exceeds(shape, span));
    RfOptShape h_shape = shapes.h_shape;
    RfShape v_shape = shapes.v_shape;

    StructPatEnv env = {context, fields, v_shape};
    RfListItemVec item_vec = rf_itemize_list(context->snippet_provider, fields->len, terminator, SV_LIT(","),
                                             struct_pat_lo, struct_pat_hi, struct_pat_item, &env,
                                             rf_sp_span_after(context->snippet_provider, span, SV_LIT("{")), span.hi,
                                             false);

    RfDefinitiveListTactic tactic = rf_struct_lit_tactic(h_shape, context, &item_vec);
    RfShape nested_shape = rf_shape_for_tactic(tactic, h_shape, v_shape);
    RfListFormatting fmt = rf_struct_lit_formatting(nested_shape, tactic, context, false);

    StrView fields_str;
    RF_TRY(fields_str, rf_write_list(&item_vec, &fmt));
    size_t one_line_width = h_shape.has ? h_shape.v.width : 0;

    if (ellipsis) {
        StrView indent = rf_indent_to_string(nested_shape.indent, context->config);
        Str out = STR_INIT;
        rust_format_pattern_rest(&out, fields_str, indent, one_line_width,
                                 rf_list_formatting_needs_trailing_separator(&fmt));
        fields_str = rf_take_str(&out);
    }

    // ast::Pat doesn't have attrs so use &[]
    static const AttrVec kNoAttrs = {NULL, 0, 0};
    StrView wrapped;
    RF_TRY(wrapped, rf_wrap_struct_field(context, &kNoAttrs, fields_str, shape, v_shape, one_line_width));
    return rf_ok(rf_concat4(path_str, SV_LIT(" {"), wrapped, SV_LIT("}")));
}

typedef struct {
    const RfCtx *context;
    const RfTuplePatField *patterns;
    RfShape shape;
} WildcardEnv;

static uint32_t wildcard_lo(void *env, size_t i) {
    const WildcardEnv *e = env;
    return rf_spanned_tuple_pat_field(&e->patterns[i]).lo;
}

static uint32_t wildcard_hi(void *env, size_t i) {
    const WildcardEnv *e = env;
    return rf_spanned_tuple_pat_field(&e->patterns[i]).hi;
}

static RfResult wildcard_item(void *env, size_t i) {
    const WildcardEnv *e = env;
    return rf_rewrite_tuple_pat_field(e->context, &e->patterns[i], e->shape);
}

static size_t count_wildcard_suffix_len(const RfCtx *context, const RfTuplePatField *patterns, size_t n, Span span,
                                        RfShape shape) {
    size_t suffix_len = 0;

    WildcardEnv env = {context, patterns, shape};
    RfListItemVec items = rf_itemize_list(context->snippet_provider, n, SV_LIT(")"), SV_LIT(","), wildcard_lo,
                                          wildcard_hi, wildcard_item, &env,
                                          rf_sp_span_after(context->snippet_provider, span, SV_LIT("(")), span.hi - 1,
                                          false);

    for (size_t k = items.len; k-- > 0;) {
        const RfListItem *item = &items.items[k];
        if (!(item->item.ok && sv_eq(item->item.v, SV_LIT("_")))) break;
        suffix_len += 1;

        if (rf_list_item_has_comment(item)) break;
    }

    return suffix_len;
}

static RfResult rewrite_tuple_pat(const PatPtrVec *pats, RfOpt path_str, Span span, const RfCtx *context,
                                  RfShape shape) {
    if (pats->len == 0) {
        return rf_ok(rf_concat(path_str.has ? path_str.v : SV_LIT(""), SV_LIT("()")));
    }
    RfTuplePatField *pat_vec = arena_calloc(rf_arena(), pats->len, sizeof(RfTuplePatField));
    for (size_t i = 0; i < pats->len; i++) {
        pat_vec[i].pat = pats->items[i];
        pat_vec[i].dotdot = false;
        pat_vec[i].span.lo = 0;
        pat_vec[i].span.hi = 0;
    }
    size_t n = pats->len;

    size_t wildcard_suffix_len = count_wildcard_suffix_len(context, pat_vec, n, span, shape);
    // non-default config: condense_wildcard_suffixes (only taken when it is true and
    // wildcard_suffix_len >= 2).
    (void)wildcard_suffix_len;

    bool is_last_pat_dotdot = n != 0 && tuple_pat_field_is_dotdot(&pat_vec[n - 1]);
    bool add_comma = rust_format_tuple_pattern_comma(n, path_str.has, is_last_pat_dotdot);
    StrView path = path_str.has ? path_str.v : SV_LIT("");

    RfRwNodeVec items = {NULL, 0, 0};
    for (size_t i = 0; i < n; i++) rf_push(&items, rf_rw_tuple_pat_field(&pat_vec[i]));
    RfOptSeparatorTactic force = {add_comma, RF_SEP_TACTIC_ALWAYS};
    return rf_rewrite_with_parens(context, path, &items, shape, span, rf_config_max_width(context->config), force);
}

typedef struct {
    const RfCtx *rewrite;
    const Pat *sub;
    RfShape shape;
    RfResult failure;
} BindingCtx;

static bool binding_save(BindingCtx *c, RfResult result, StrView *out) {
    if (!result.ok) {
        c->failure = result;
        return false;
    }
    *out = present(result.v);
    return true;
}

static uint32_t binding_find(void *data, uint32_t lo, uint32_t hi, StrView token, bool after) {
    const RfSnippetProvider *provider = ((BindingCtx *)data)->rewrite->snippet_provider;
    Span span = rf_mk_sp(lo, hi);
    return after ? rf_sp_span_after(provider, span, token) : rf_sp_span_before(provider, span, token);
}

static bool binding_rewrite_sub(void *data, size_t width, StrView *out) {
    BindingCtx *c = data;
    return binding_save(c, rf_rewrite_pat(c->rewrite, c->sub, rf_shape_legacy(width, c->shape.indent)), out);
}

static bool binding_combine(void *data, StrView left, StrView right, uint32_t lo, uint32_t hi, StrView *out) {
    BindingCtx *c = data;
    return binding_save(c,
                        rf_combine_strs_with_missing_comments(c->rewrite, present(left), present(right),
                                                              rf_mk_sp(lo, hi), c->shape, true),
                        out);
}

static RfResult rewrite_ident_pat(const RfCtx *context, const Pat *self, RfShape shape) {
    StrView mut_prefix = rf_trim(rf_format_mutability(self->mutbl));

    StrView ref_kw = sv_make(NULL, 0), pin_infix = sv_make(NULL, 0), mut_infix = sv_make(NULL, 0);
    if (self->by_ref) {
        RfPinMut pm = rf_format_pinnedness_and_mutability(self->pinned, self->by_ref_mutbl);
        ref_kw = SV_LIT("ref");
        pin_infix = rf_trim(pm.pinnedness);
        mut_infix = rf_trim(pm.mutability);
    }
    StrView id_str = rf_rewrite_ident(context, &self->ident);
    BindingCtx state;
    state.rewrite = context;
    state.sub = self->sub;
    state.shape = shape;
    state.failure = rf_err_unknown();
    static const RustFormatBindingOps ops = {binding_find, binding_rewrite_sub, binding_combine};
    RustFormatBinding binding;
    binding.lo = self->span.lo;
    binding.hi = self->span.hi;
    binding.name_lo = self->ident.span.lo;
    binding.name_hi = self->ident.span.hi;
    binding.sub_lo = self->sub ? self->sub->span.lo : 0;
    binding.mut = mut_prefix;
    binding.ref = ref_kw;
    binding.pin = pin_infix;
    binding.ref_mut = mut_infix;
    binding.name = id_str;
    binding.width = shape.width;
    binding.has_sub = self->sub != NULL;
    StrView output = sv_make(NULL, 0);
    switch (rust_format_rewrite_binding(binding, &ops, &state, &output)) {
    case RUST_BINDING_OK: return rf_ok(rf_keep(output));
    case RUST_BINDING_WIDTH: return rf_err(rf_error_exceeds(shape.width, rf_spanned_pat(self->sub)));
    case RUST_BINDING_PIN: rf_panic("pin_infix necessarily follows a ref", self->span.lo);
    case RUST_BINDING_REF_MUT: rf_panic("mut_infix necessarily follows a pin or ref", self->span.lo);
    default: return state.failure;
    }
}

/// Returns `true` if the given pattern is "short".
/// A short pattern is defined by the following grammar:
///
/// `[small, ntp]`:
///     - single token
///     - `&[single-line, ntp]`
///
/// `[small]`:
///     - `[small, ntp]`
///     - unary tuple constructor `([small, ntp])`
///     - `&[small]`
static const void *pattern_element(const void *node, size_t index) { return ((const Pat *)node)->elems.items[index]; }

bool rf_is_short_pattern(const RfCtx *context, const Pat *pat, StrView pat_str) {
    uint32_t offset = 0;
    uint8_t status = rust_format_short_pattern(pat, pat_str, rf_config_style_edition(context->config) <= RF_STYLE_2024,
                                               pattern_view, pattern_element, &offset);
    switch (status) {
    case RUST_PATTERN_MISSING: rf_panic("is_short_pattern: PatKind::Missing", offset);
    case RUST_PATTERN_BAD_NEGATED: rf_panic("is_short_pattern: unexpected negated pattern expression", offset);
    case RUST_PATTERN_BAD_EXPR: rf_panic("is_short_pattern: unexpected pattern expression", offset);
    default: return status == RUST_PATTERN_SHORT;
    }
}

Span rf_spanned_range_operand(const RfRangeOperand *x) { return x->span; }

RfResult rf_rewrite_range_operand(const RfCtx *ctx, const RfRangeOperand *x, RfShape shape) {
    if (!x->operand) return rf_ok(SV_LIT(""));
    return rf_rewrite_expr(ctx, x->operand, shape);
}

static RfResult rewrite_pat_inner(const RfCtx *context, const Pat *x, RfShape shape) {
    switch (x->kind) {
    case RUST_AST_PAT_Missing: rf_panic("rewrite Pat: PatKind::Missing", x->span.lo);
    case RUST_AST_PAT_Or: {
        StrViewVec pat_strs = {NULL, 0, 0};
        for (size_t i = 0; i < x->elems.len; i++) {
            StrView s;
            RF_TRY(s, rf_rewrite_pat(context, x->elems.items[i], shape));
            rf_push(&pat_strs, s);
        }

        bool use_mixed_layout = true;
        for (size_t i = 0; i < x->elems.len; i++) {
            if (!rf_is_short_pattern(context, x->elems.items[i], pat_strs.items[i])) {
                use_mixed_layout = false;
                break;
            }
        }
        RfListItemVec items = {NULL, 0, 0};
        for (size_t i = 0; i < pat_strs.len; i++) rf_push(&items, rf_list_item_from_str(pat_strs.items[i]));
        RfDefinitiveListTactic tactic =
            use_mixed_layout ? rf_dlt(RF_DLT_MIXED)
                             : rf_definitive_tactic(items.items, items.len, rf_lt(RF_LT_HORIZONTAL_VERTICAL),
                                                    RF_SEPARATOR_VERTICAL_BAR, shape.width);
        RfListFormatting fmt = rf_list_formatting_new(shape, context->config);
        // binop_separator() = Front.
        fmt.tactic = tactic;
        fmt.separator = SV_LIT(" |");
        fmt.separator_place = RF_SEP_PLACE_FRONT;
        fmt.ends_with_newline = false;
        return rf_write_list(&items, &fmt);
    }
    case RUST_AST_PAT_Box: {
        RfRwNode sub = rf_rw_pat(x->sub);
        return rf_rewrite_unary_prefix(context, SV_LIT("box "), &sub, shape);
    }
    case RUST_AST_PAT_Ident: return rewrite_ident_pat(context, x, shape);
    case RUST_AST_PAT_Wild:
        if (1 <= shape.width) return rf_ok(SV_LIT("_"));
        return rf_err(rf_error_exceeds(1, x->span));
    case RUST_AST_PAT_Rest:
        if (1 <= shape.width) return rf_ok(SV_LIT(".."));
        return rf_err(rf_error_exceeds(1, x->span));
    case RUST_AST_PAT_Never: return rf_err_unknown();
    case RUST_AST_PAT_Range:
        return rf_rewrite_range_pat(context, shape, x->range_lo, x->range_hi, x->range_end, x->range_end_span,
                                    x->span);
    case RUST_AST_PAT_Ref: {
        RfPinMut pm = rf_format_pinnedness_and_mutability(x->pinned, x->mutbl);
        StrView prefix = rf_concat3(SV_LIT("&"), pm.pinnedness, pm.mutability);
        RfRwNode sub = rf_rw_pat(x->sub);
        return rf_rewrite_unary_prefix(context, prefix, &sub, shape);
    }
    case RUST_AST_PAT_Tuple: return rewrite_tuple_pat(&x->elems, rf_none(), x->span, context, shape);
    case RUST_AST_PAT_Path: return rf_rewrite_path(context, RF_PATH_CTX_EXPR, x->qself, x->path, shape);
    case RUST_AST_PAT_TupleStruct: {
        StrView path_str;
        RF_TRY(path_str, rf_rewrite_path(context, RF_PATH_CTX_EXPR, x->qself, x->path, shape));
        return rewrite_tuple_pat(&x->elems, rf_some(path_str), x->span, context, shape);
    }
    case RUST_AST_PAT_Expr: return rf_rewrite_expr(context, x->expr, shape);
    case RUST_AST_PAT_Slice: {
        if (rf_config_style_edition(context->config) <= RF_STYLE_2021) {
            StrViewVec rw = {NULL, 0, 0};
            for (size_t i = 0; i < x->elems.len; i++) {
                const Pat *p = x->elems.items[i];
                RfResult r = rf_rewrite_pat(context, p, shape);
                rf_push(&rw, r.ok ? r.v : rf_ctx_snippet(context, p->span));
            }
            return rf_ok(rf_concat3(SV_LIT("["), rf_join(&rw, SV_LIT(", ")), SV_LIT("]")));
        }
        RfRwNodeVec items = {NULL, 0, 0};
        for (size_t i = 0; i < x->elems.len; i++) rf_push(&items, rf_rw_pat(x->elems.items[i]));
        RfOptSeparatorTactic no_sep = {false, RF_SEP_TACTIC_NEVER};
        RfOptDelimiter no_delim = {false, RF_DELIM_BRACKET};
        return rf_rewrite_with_square_brackets(context, SV_LIT(""), &items, shape, x->span, no_sep, no_delim);
    }
    case RUST_AST_PAT_Struct:
        return rewrite_struct_pat(x->qself, x->path, &x->fields, x->rest == PatRest_Rest, x->span, context, shape);
    case RUST_AST_PAT_MacCall: return rf_rewrite_macro(x->mac, context, shape, RF_MACRO_POS_PAT, x->span);
    case RUST_AST_PAT_Paren: {
        RfOptShape s1 = rf_shape_offset_left(shape, 1);
        if (!s1.has) return rf_err(rf_shape_exceeds(shape, x->span));
        RfOptShape s2 = rf_shape_sub_width(s1.v, 1);
        if (!s2.has) return rf_err(rf_shape_exceeds(s1.v, x->span));
        StrView inner_pat;
        RF_TRY(inner_pat, rf_rewrite_pat(context, x->sub, s2.v));
        return rf_ok(rf_concat3(SV_LIT("("), inner_pat, SV_LIT(")")));
    }
    case RUST_AST_PAT_Guard: return rf_ok(rf_ctx_snippet(context, x->span));
    case RUST_AST_PAT_Deref: return rf_err_unknown();
    case RUST_AST_PAT_Err: return rf_err_unknown();
    }
    return rf_err_unknown();
}

RfResult rf_rewrite_pat(const RfCtx *context, const Pat *x, RfShape shape) {
    rf_depth_enter(context->state);
    RfResult r = rewrite_pat_inner(context, x, shape);
    rf_depth_leave(context->state);
    return r;
}

RfResult rf_rewrite_range_pat(const RfCtx *context, RfShape shape, const Expr *lhs, const Expr *rhs,
                              RangeEndKind end_kind, Span end_span, Span span) {
    StrView infix = sv_from_cstr(rust_format_pattern_range_operator((uint8_t)end_kind));
    // non-default config: spaces_around_ranges
    Span lspan = rf_mk_sp(span.lo, end_span.lo);  // span.with_hi(end_kind.span.lo())
    Span rspan = rf_mk_sp(end_span.hi, span.hi);  // span.with_lo(end_kind.span.hi())
    RfRangeOperand l = {lhs, lspan};
    RfRangeOperand r = {rhs, rspan};
    RfRwNode ln = rf_rw_range_operand(&l);
    RfRwNode rn = rf_rw_range_operand(&r);
    return rf_rewrite_pair(&ln, &rn, rf_pair_parts_infix(infix), context, shape, RF_SEP_PLACE_FRONT);
}

RfResult rf_rewrite_pat_field(const RfCtx *context, const PatField *x, RfShape shape) {
    uint32_t hi_pos = x->attrs.len == 0 ? x->pat->span.lo : x->attrs.items[x->attrs.len - 1].span.hi;

    StrView attrs_str = SV_LIT("");
    if (x->attrs.len != 0) {
        StrView a;
        RF_TRY(a, rf_rewrite_attrs(context, &x->attrs, shape));
        attrs_str = a;
    }

    StrView pat_str;
    RF_TRY(pat_str, rf_rewrite_pat(context, x->pat, shape));
    if (x->is_shorthand) {
        return rf_combine_strs_with_missing_comments(context, attrs_str, pat_str, rf_mk_sp(hi_pos, x->pat->span.lo),
                                                     shape, false);
    }
    RfShape nested_shape = rf_shape_block_indent(shape, rf_config_tab_spaces(context->config));
    StrView id_str = rf_rewrite_ident(context, &x->ident);
    bool inline_field = rust_format_pattern_field_inline(id_str, pat_str, shape.width);
    StrView indent = SV_LIT("");
    if (!inline_field) {
        StrView p2;
        RF_TRY(p2, rf_rewrite_pat(context, x->pat, nested_shape));
        pat_str = p2;
        indent = rf_indent_to_string(nested_shape.indent, context->config);
    }
    Str out = STR_INIT;
    rust_format_spell_pattern_field(&out, id_str, pat_str, indent, inline_field);
    StrView pat_and_id_str = rf_take_str(&out);
    return rf_combine_strs_with_missing_comments(context, attrs_str, pat_and_id_str,
                                                 rf_mk_sp(hi_pos, x->pat->span.lo), nested_shape, false);
}

RfResult rf_rewrite_tuple_pat_field(const RfCtx *ctx, const RfTuplePatField *x, RfShape shape) {
    if (x->dotdot) return rf_ok(SV_LIT(".."));
    return rf_rewrite_pat(ctx, x->pat, shape);
}

Span rf_spanned_tuple_pat_field(const RfTuplePatField *x) {
    if (x->dotdot) return x->span;
    return rf_spanned_pat(x->pat);
}

static bool pattern_expr_overflow(const void *ctx, const void *expr, size_t count) {
    return rf_can_be_overflowed_expr((const RfCtx *)ctx, (const Expr *)expr, count);
}

bool rf_can_be_overflowed_pat(const RfCtx *context, const RfTuplePatField *pat, size_t len) {
    return !pat->dotdot && rust_format_pattern_overflow(pat->pat, len, rf_ctx_use_block_indent(context), pattern_view,
                                                        pattern_expr_overflow, context);
}
