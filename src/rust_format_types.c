// rust_format_types.c -- rustfmt's types.rs
// Ported from rustfmt (rust-lang/rust 1.97.1 src/tools/rustfmt, MIT OR Apache-2.0).
// See rust_format_internal.h for the conventions.
#include "rust_format_internal.h"
#include "rust_format_type_core.h"

_Static_assert((int)BoundConstnessKind_Never == (int)RUST_BOUND_CONST_NEVER, "bound constness");
_Static_assert((int)BoundConstnessKind_Always == (int)RUST_BOUND_CONST_ALWAYS, "bound constness");
_Static_assert((int)BoundConstnessKind_Maybe == (int)RUST_BOUND_CONST_MAYBE, "bound constness");
_Static_assert((int)BoundPolarityKind_Positive == (int)RUST_BOUND_POSITIVE, "bound polarity");
_Static_assert((int)BoundPolarityKind_Negative == (int)RUST_BOUND_NEGATIVE, "bound polarity");
_Static_assert((int)BoundPolarityKind_Maybe == (int)RUST_BOUND_MAYBE, "bound polarity");

// A non-NULL view (a C++ std::string's data() is never null).
static StrView present(StrView s) { return s.ptr ? s : sv_make("", 0); }

static RustFormatShape c_shape(RfShape s) {
    RustFormatShape r = {s.width, {s.indent.block_indent, s.indent.alignment}, s.offset};
    return r;
}

static RfShape shape_from_c(RustFormatShape s) {
    RfShape r = {s.width, rf_indent_new(s.indent.block, s.indent.alignment), s.offset};
    return r;
}

static RfResult rewrite_generic_args(const GenericArgs *gen_args, const RfCtx *context, RfShape shape, Span span);
static RfResult join_bounds(const RfCtx *context, RfShape shape, const GenericBounds *items, bool need_indent);

static Span bound_span(const GenericBound *b) { return generic_bound_span(b); }

// ---------------------------------------------------------------------------
// rewrite_segment / rewrite_path_segments

// Formats a path segment. There are some hacks involved to correctly determine
// the segment's associated span since it's not part of the AST.
//
// The span_lo is assumed to be greater than the end of any previous segment's
// parameters and lesser or equal than the start of current segment.
//
// span_hi is assumed equal to the end of the entire path.
//
// When the segment contains a positive number of parameters, we update span_lo
// so that invariants described above will hold for the next segment.
static RfResult rewrite_segment(RfPathContext path_context, const PathSegment *segment, uint32_t *span_lo,
                                uint32_t span_hi, const RfCtx *context, RfShape shape0) {
    RfBuf result = RF_BUF_INIT;
    rf_buf_reserve(&result, 128);
    rf_buf_push(&result, rf_rewrite_ident(context, &segment->ident));

    size_t ident_len = result.len;
    Span span = rf_mk_sp(*span_lo, span_hi);
    // use_block_indent() is always true: offset_left (shrink_left is the Visual branch).
    RfOptShape shape = rf_shape_offset_left(shape0, ident_len);
    if (!shape.has) return rf_err(rf_shape_exceeds(shape0, span));

    if (segment->args) {
        StrView generics_str;
        RF_TRY(generics_str, rewrite_generic_args(segment->args, context, shape.v, rf_mk_sp(*span_lo, span_hi)));
        const GenericArgs *data = segment->args;
        if (data->kind == GenericArgs_AngleBracketed && data->args.len != 0) {
            // HACK: squeeze out the span between the identifier and the parameters.
            // The hack is required so that we don't remove the separator inside macro calls.
            // This does not work in the presence of comment, hoping that people are
            // sane about where to put their comment.
            StrView separator_snippet = rf_ctx_snippet(context, rf_mk_sp(segment->ident.span.hi, data->span.lo));
            if (rust_format_type_path_separator(path_context == RF_PATH_CTX_EXPR, rf_ctx_inside_macro(context),
                                                separator_snippet))
                rf_buf_push(&result, SV_LIT("::"));

            // Update position of last bracket.
            *span_lo = rf_sp_span_after(context->snippet_provider, rf_mk_sp(*span_lo, span_hi), SV_LIT("<"));
        }
        rf_buf_push(&result, generics_str);
    }

    return rf_ok(rf_buf_view(&result));
}

// ---------------------------------------------------------------------------
// format_function_type (Fn(A) -> B sugar and fn pointers)

// If the return type is multi-lined, then force to use multiple lines for
// arguments as well.
static RfDefinitiveListTactic get_tactics(const RfListItem *items, size_t n, StrView output, RfShape shape) {
    size_t budget;
    if (!rust_format_type_fn_arg_width(output, shape.width, &budget)) return rf_dlt(RF_DLT_VERTICAL);
    return rf_definitive_tactic(items, n, rf_lt(RF_LT_HORIZONTAL_VERTICAL), RF_SEPARATOR_COMMA, budget);
}

// The C++ template over rust::Ty (Fn(A) sugar) and rust::Param (fn pointers).
typedef struct {
    const RfCtx *context;
    bool params;  // items are Param * (else Ty *)
    void *const *items;
    RfShape list_shape;
} FnTypeEnv;

static uint32_t fn_type_lo(void *env, size_t i) {
    const FnTypeEnv *e = env;
    return e->params ? rf_spanned_param((const Param *)e->items[i]).lo : rf_spanned_ty((const Ty *)e->items[i]).lo;
}

static uint32_t fn_type_hi(void *env, size_t i) {
    const FnTypeEnv *e = env;
    return e->params ? rf_spanned_param((const Param *)e->items[i]).hi : rf_spanned_ty((const Ty *)e->items[i]).hi;
}

static RfResult fn_type_item(void *env, size_t i) {
    const FnTypeEnv *e = env;
    return e->params ? rf_rewrite_param(e->context, (const Param *)e->items[i], e->list_shape)
                     : rf_rewrite_ty(e->context, (const Ty *)e->items[i], e->list_shape);
}

static RfResult format_function_type(bool params, void *const *inputs, size_t n_inputs, const FnRetTy *output_ty,
                                     bool variadic, Span span, const RfCtx *context, RfShape shape) {
    RustFormatShape source = c_shape(shape);
    RustFormatShape return_shape, arguments;
    if (!rust_format_function_shapes(source, rf_config_tab_spaces(context->config), rf_config_max_width(context->config),
                                     &return_shape, &arguments))
        return rf_err(rf_error_exceeds(shape.width, span));
    StrView output = SV_LIT("");
    if (output_ty->ty) {
        StrView type_str;
        RF_TRY(type_str, rf_rewrite_ty(context, output_ty->ty, shape_from_c(return_shape)));
        output = rf_concat(SV_LIT(" -> "), type_str);
    }

    RfShape list_shape = shape_from_c(arguments);
    StrView inner = rf_indent_to_string_with_newline(list_shape.indent, context->config);
    StrView outer = rf_indent_to_string_with_newline(rf_shape_block(shape).indent, context->config);
    bool is_inputs_empty = n_inputs == 0;
    uint32_t list_lo = rf_sp_span_after(context->snippet_provider, span, SV_LIT("("));
    StrView list_str;
    RfDefinitiveListTactic tactic;
    if (is_inputs_empty) {
        tactic = get_tactics(NULL, 0, output, shape);
        uint32_t list_hi = rf_sp_span_before(context->snippet_provider, span, SV_LIT(")"));
        RfOpt snip = rf_sp_span_to_snippet(context->snippet_provider, rf_mk_sp(list_lo, list_hi));
        if (!snip.has) return rf_err_unknown();
        Str rendered = STR_INIT;
        rust_format_function_empty_args(&rendered, snip.v, inner, outer);
        list_str = rf_take_str(&rendered);
    } else {
        FnTypeEnv env = {context, params, inputs, list_shape};
        RfListItemVec item_vec = rf_itemize_list(context->snippet_provider, n_inputs, SV_LIT(")"), SV_LIT(","),
                                                 fn_type_lo, fn_type_hi, fn_type_item, &env, list_lo, span.hi, false);

        tactic = get_tactics(item_vec.items, item_vec.len, output, shape);
        // !use_block_indent() is always false; trailing_comma() = Vertical.
        RfSeparatorTactic trailing_separator = variadic ? RF_SEP_TACTIC_NEVER : RF_SEP_TACTIC_VERTICAL;

        RfListFormatting fmt = rf_list_formatting_new(list_shape, context->config);
        fmt.tactic = tactic;
        fmt.trailing_separator = trailing_separator;
        fmt.ends_with_newline = rf_dlt_ends_with_newline(tactic, rf_config_indent_style(context->config));
        fmt.preserve_newline = true;
        RF_TRY(list_str, rf_write_list(&item_vec, &fmt));
    }

    bool vertical = !rf_dlt_eq(tactic, rf_dlt(RF_DLT_HORIZONTAL)) && !is_inputs_empty;
    StrView return_indent = rf_indent_to_string(list_shape.indent, context->config);
    Str rendered = STR_INIT;
    rust_format_spell_function_type(&rendered, list_str, output, inner, outer, return_indent, shape.width, vertical);
    return rf_ok(rf_take_str(&rendered));
}

static StrView type_bound_colon(const RfCtx *context) { return rf_colon_spaces(context->config); }

static RfResult rewrite_generic_args(const GenericArgs *gen_args, const RfCtx *context, RfShape shape, Span span) {
    switch (gen_args->kind) {
    case GenericArgs_AngleBracketed: {
        if (gen_args->args.len == 0) return rf_ok(SV_LIT(""));
        size_t n = gen_args->args.len;
        RfSegmentParam *params = arena_calloc(rf_arena(), n, sizeof(RfSegmentParam));
        for (size_t i = 0; i < n; i++) params[i] = rf_segment_param_from_generic_arg(&gen_args->args.items[i]);
        RfRwNodeVec args = {NULL, 0, 0};
        for (size_t i = 0; i < n; i++) rf_push(&args, rf_rw_segment_param(&params[i]));
        return rf_rewrite_with_angle_brackets(context, SV_LIT(""), &args, shape, span);
    }
    case GenericArgs_Parenthesized:
        return format_function_type(false, (void *const *)gen_args->inputs.items, gen_args->inputs.len,
                                    &gen_args->output, false, gen_args->span, context, shape);
    case GenericArgs_ParenthesizedElided: return rf_ok(SV_LIT("(..)"));
    }
    return rf_err_unknown();
}

static RfResult rewrite_bounded_lifetime(const Lifetime *lt, const GenericBounds *bounds, Span span,
                                         const RfCtx *context, RfShape shape0) {
    StrView result;
    RF_TRY(result, rf_rewrite_lifetime(context, lt, shape0));

    if (bounds->len == 0) return rf_ok(result);
    StrView colon = type_bound_colon(context);
    size_t overhead = rf_last_line_width(result) + colon.len;
    RfOptShape shape = rf_shape_sub_width(shape0, overhead);
    if (!shape.has) return rf_err(rf_shape_exceeds(shape0, span));
    StrView joined;
    RF_TRY(joined, join_bounds(context, shape.v, bounds, true));
    return rf_ok(rf_concat3(result, colon, joined));
}

static RfResult rewrite_fn_ptr(const FnPtrTy *fn_ptr, Span span, const RfCtx *context, RfShape shape) {
    RfBuf result = RF_BUF_INIT;
    rf_buf_reserve(&result, 128);

    RfOpt lifetime_str = rf_rewrite_bound_params(context, shape, &fn_ptr->generic_params);
    if (lifetime_str.has) {
        rf_buf_push(&result, SV_LIT("for<"));
        // 6 = "for<> ".len(), 4 = "for<".
        // This doesn't work out so nicely for multiline situation with lots of
        // rightward drift. If that is a problem, we could use the list stuff.
        rf_buf_push(&result, lifetime_str.v);
        rf_buf_push(&result, SV_LIT("> "));
    }

    rf_buf_push(&result, rf_format_safety(&fn_ptr->safety));

    // force_explicit_abi() is true.
    rf_buf_push(&result, rf_format_extern(context, &fn_ptr->ext, rf_config_force_explicit_abi(context->config)));

    rf_buf_push(&result, SV_LIT("fn"));

    // use_block_indent(): offset_left (visual_indent + sub_width is the Visual branch).
    RfOptShape func_ty_shape = rf_shape_offset_left(shape, result.len);
    if (!func_ty_shape.has) return rf_err(rf_shape_exceeds(shape, span));

    StrView rewrite;
    RF_TRY(rewrite, format_function_type(true, (void *const *)fn_ptr->decl->inputs.items, fn_ptr->decl->inputs.len,
                                         &fn_ptr->decl->output, fn_decl_c_variadic(fn_ptr->decl), span, context,
                                         func_ty_shape.v));

    rf_buf_push(&result, rewrite);
    return rf_ok(rf_buf_view(&result));
}

static bool bound_is_lifetime(const void *opaque, size_t index) {
    return ((const GenericBounds *)opaque)->items[index].kind == GenericBound_Outlives;
}

static bool is_generic_bounds_in_order(const GenericBounds *bounds) {
    return rust_format_bounds_ordered(bounds->len, bound_is_lifetime, bounds);
}

static bool is_bound_extendable(StrView text, const GenericBound *bound) {
    return rust_format_bound_extendable(text, bound->kind == GenericBound_Outlives);
}

// Whether a GenericBound item is a PathSegment segment that includes internal array
// that contains more than one item
static bool is_item_with_multi_items_array(const GenericBound *item) {
    switch (item->kind) {
    case GenericBound_Trait: {
        const PathSegmentVec *segments = &item->trait.trait_ref->segments;
        if (segments->len > 1) return true;
        if (segments->len == 0) rf_panic("join_bounds: empty trait path", bound_span(item).lo);
        const GenericArgs *args_in = segments->items[0].args;
        if (args_in) {
            return args_in->kind == GenericArgs_AngleBracketed && args_in->args.len > 1;
        }
        return false;
    }
    case GenericBound_Use: return item->use_args.len > 1;
    default: return false;
    }
}

static RfResult join_bounds_inner(const RfCtx *context, RfShape shape0, const GenericBounds *items, bool need_indent,
                                  bool force_newline) {
    bool generic_bounds_in_order = is_generic_bounds_in_order(items);

    // try_fold state: (strs, prev_trailing_span, prev_extendable)
    StrView strs = SV_LIT("");
    RfOptSpan prev_trailing_span = {false, {0, 0}};
    bool prev_extendable = false;
    for (size_t i = 0; i < items->len; i++) {
        const GenericBound *item = &items->items[i];
        RfOptSpan trailing_span = {false, {0, 0}};
        if (i < items->len - 1) {
            uint32_t hi = rf_sp_span_before(context->snippet_provider,
                                            rf_mk_sp(bound_span(&items->items[i + 1]).lo, bound_span(item).hi),
                                            SV_LIT("+"));
            trailing_span.has = true;
            trailing_span.v = rf_mk_sp(bound_span(item).hi, hi);
        }
        RfOptSpan leading_span = {false, {0, 0}};
        bool has_leading_comment = false;
        if (i > 0) {
            uint32_t lo = rf_sp_span_after(context->snippet_provider,
                                           rf_mk_sp(bound_span(&items->items[i - 1]).hi, bound_span(item).lo),
                                           SV_LIT("+"));
            Span span = rf_mk_sp(lo, bound_span(item).lo);
            bool has_comments = rf_contains_comment(rf_ctx_snippet(context, span));
            leading_span.has = true;
            leading_span.v = rf_mk_sp(lo, bound_span(item).lo);
            has_leading_comment = has_comments;
        }
        bool prev_has_trailing_comment =
            prev_trailing_span.has ? rf_contains_comment(rf_ctx_snippet(context, prev_trailing_span.v)) : false;

        RfShape shape = (need_indent && force_newline)
                            ? rf_shape_with_max_width(rf_shape_block_indent(shape0, rf_config_tab_spaces(context->config)),
                                                      context->config)
                            : shape0;
        bool wrap = force_newline && (!prev_extendable || !generic_bounds_in_order);
        StrView indent = wrap ? rf_indent_to_string_with_newline(shape.indent, context->config) : SV_LIT("");
        Str spacing = STR_INIT;
        rust_format_bound_joiner(&spacing, indent, wrap, has_leading_comment, prev_has_trailing_comment);
        StrView joiner = rf_take_str(&spacing);

        bool extendable;
        StrView trailing_str;
        if (i == 0) {
            StrView bound_str;
            RF_TRY(bound_str, rf_rewrite_generic_bound(context, item, shape));
            extendable = is_bound_extendable(bound_str, item);
            trailing_str = bound_str;
        } else {
            StrView bound_str;
            RF_TRY(bound_str, rf_rewrite_generic_bound(context, item, shape));
            if (leading_span.has && has_leading_comment) {
                extendable = is_bound_extendable(bound_str, item);
                StrView combined;
                RF_TRY(combined,
                       rf_combine_strs_with_missing_comments(context, joiner, bound_str, leading_span.v, shape, true));
                trailing_str = combined;
            } else {
                extendable = is_bound_extendable(bound_str, item);
                trailing_str = rf_concat(joiner, bound_str);
            }
        }
        if (prev_trailing_span.has && prev_has_trailing_comment) {
            StrView v;
            RF_TRY(v, rf_combine_strs_with_missing_comments(context, strs, trailing_str, prev_trailing_span.v, shape,
                                                            true));
            strs = v;
        } else {
            strs = rf_concat(strs, trailing_str);
        }
        prev_trailing_span = trailing_span;
        prev_extendable = extendable;
    }

    bool legacy = rf_config_style_edition(context->config) <= RF_STYLE_2021;
    bool retry = rust_format_bound_retry(strs, shape0.width, items->len, force_newline, legacy);
    if (retry && (items->len > 1 || is_item_with_multi_items_array(&items->items[0])))
        return join_bounds_inner(context, shape0, items, need_indent, true);
    return rf_ok(strs);
}

static RfResult join_bounds(const RfCtx *context, RfShape shape, const GenericBounds *items, bool need_indent) {
    return join_bounds_inner(context, shape, items, need_indent, false);
}

static Span bounds_span(const GenericBounds *b) {
    Span s = {0, 0};
    if (b->len == 0) return s;
    s.lo = bound_span(&b->items[0]).lo;
    s.hi = bound_span(&b->items[b->len - 1]).hi;
    return s;
}

// ---------------------------------------------------------------------------
// rewrite_path

typedef struct {
    const RfCtx *rewrite;
    const Path *path;
    const QSelf *qself;
    RfPathContext path_context;
    RfResult failure;
} PathCtx;

static bool path_append(PathCtx *c, RfResult result, Str *out) {
    if (!result.ok) {
        c->failure = result;
        return false;
    }
    str_append(out, result.v);
    return true;
}

static bool path_root(const void *data, size_t index) {
    return sv_eq(((const PathCtx *)data)->path->segments.items[index].ident.name, SV_LIT("{{root}}"));
}

static bool path_segment(void *data, size_t index, bool trait, RustFormatShape cs, uint32_t *lo, Str *out) {
    PathCtx *c = data;
    return path_append(c,
                       rewrite_segment(trait ? RF_PATH_CTX_TYPE : c->path_context, &c->path->segments.items[index], lo,
                                       c->path->span.hi, c->rewrite, shape_from_c(cs)),
                       out);
}

static bool path_self_type(void *data, RustFormatShape cs, Str *out) {
    PathCtx *c = data;
    return path_append(c, rf_rewrite_ty(c->rewrite, c->qself->ty, shape_from_c(cs)), out);
}

// Does not wrap on simple segments.
RfResult rf_rewrite_path(const RfCtx *context, RfPathContext path_context, const QSelf *qself, const Path *path,
                         RfShape shape) {
    PathCtx state;
    state.rewrite = context;
    state.path = path;
    state.qself = qself;
    state.path_context = path_context;
    state.failure = rf_err_unknown();
    static const RustFormatTypePathOps ops = {path_root, path_segment, path_self_type};
    RustFormatShape source = c_shape(shape);
    RustFormatTypePath input;
    input.count = path->segments.len;
    input.skip = qself ? qself->position : 0;
    input.span_lo = path->span.lo;
    input.self_end = qself ? qself->ty->span.hi : 0;
    input.global = rf_path_is_global(path);
    input.qualified = qself != NULL;
    input.import_path = path_context == RF_PATH_CTX_IMPORT;
    Str out = STR_INIT;
    size_t failure_width = 0;
    uint32_t failure_lo = 0;
    uint8_t status = rust_format_type_path(&out, input, source, &ops, &state, &failure_width, &failure_lo);
    StrView result = rf_take_str(&out);
    if (status == RUST_TYPE_PATH_WIDTH) return rf_err(rf_error_exceeds(failure_width, rf_mk_sp(failure_lo, path->span.hi)));
    if (status == RUST_TYPE_PATH_REWRITE) return state.failure;
    return rf_ok(result);
}

// ---------------------------------------------------------------------------
// SegmentParam

RfSegmentParam rf_segment_param_from_generic_arg(const AngleBracketedArg *arg) {
    RfSegmentParam p;
    p.kind = RF_SEGMENT_PARAM_TYPE;
    p.konst = NULL;
    p.lifetime = NULL;
    p.ty = NULL;
    p.binding = NULL;
    if (arg->is_constraint) {
        p.kind = RF_SEGMENT_PARAM_BINDING;
        p.binding = arg->constraint;
        return p;
    }
    switch (arg->arg.kind) {
    case GenericArg_Lifetime:
        p.kind = RF_SEGMENT_PARAM_LIFETIME;
        p.lifetime = &arg->arg.lifetime;
        break;
    case GenericArg_Type:
        p.kind = RF_SEGMENT_PARAM_TYPE;
        p.ty = arg->arg.ty;
        break;
    case GenericArg_Const:
        p.kind = RF_SEGMENT_PARAM_CONST;
        p.konst = &arg->arg.konst;
        break;
    }
    return p;
}

Span rf_spanned_segment_param(const RfSegmentParam *x) {
    switch (x->kind) {
    case RF_SEGMENT_PARAM_CONST: return x->konst->value->span;
    case RF_SEGMENT_PARAM_LIFETIME: return x->lifetime->ident.span;
    case RF_SEGMENT_PARAM_TYPE: return x->ty->span;
    case RF_SEGMENT_PARAM_BINDING: return x->binding->span;
    }
    Span s = {0, 0};
    return s;
}

RfResult rf_rewrite_segment_param(const RfCtx *ctx, const RfSegmentParam *x, RfShape shape) {
    switch (x->kind) {
    case RF_SEGMENT_PARAM_CONST: return rf_rewrite_anon_const(ctx, x->konst, shape);
    case RF_SEGMENT_PARAM_LIFETIME: return rf_rewrite_lifetime(ctx, x->lifetime, shape);
    case RF_SEGMENT_PARAM_TYPE: return rf_rewrite_ty(ctx, x->ty, shape);
    case RF_SEGMENT_PARAM_BINDING: return rf_rewrite_assoc_item_constraint(ctx, x->binding, shape);
    }
    return rf_err_unknown();
}

RfResult rf_rewrite_precise_capturing_arg(const RfCtx *ctx, const PreciseCapturingArg *x, RfShape shape) {
    if (x->is_lifetime) return rf_rewrite_lifetime(ctx, &x->lifetime, shape);
    return rf_rewrite_path(ctx, RF_PATH_CTX_TYPE, NULL, x->path, shape);
}

typedef struct {
    const RfCtx *rewrite;
    const AssocItemConstraint *constraint;
    RfResult failure;
} AssocCtx;

static bool assoc_rewrite(void *data, RustFormatShape next, bool args, Str *buffer) {
    AssocCtx *c = data;
    const AssocItemConstraint *node = c->constraint;
    RfShape inner = shape_from_c(next);
    RfResult rewritten;
    if (args) {
        rewritten = rewrite_generic_args(node->gen_args, c->rewrite, inner, node->gen_args->span);
    } else if (node->is_equality) {
        rewritten = node->term_ty ? rf_rewrite_ty(c->rewrite, node->term_ty, inner)
                                  : rf_rewrite_anon_const(c->rewrite, &node->term_const, inner);
    } else {
        static const GenericBounds empty = {NULL, 0, 0};
        rewritten = rf_rewrite_generic_bounds(c->rewrite, node->bounds ? node->bounds : &empty, inner);
    }
    if (!rewritten.ok) {
        c->failure = rewritten;
        return false;
    }
    str_append(buffer, rewritten.v);
    return true;
}

RfResult rf_rewrite_assoc_item_constraint(const RfCtx *context, const AssocItemConstraint *x, RfShape shape) {
    AssocCtx state = {context, x, rf_err_unknown()};
    RustFormatShape source = c_shape(shape);
    Str out = STR_INIT;
    uint8_t status = rust_format_assoc_constraint(&out, rf_rewrite_ident(context, &x->ident), x->gen_args != NULL,
                                                  x->is_equality, source, assoc_rewrite, &state);
    StrView result = rf_take_str(&out);
    if (status == RUST_TYPE_PARAM_WIDTH) return rf_err(rf_error_exceeds(shape.width, x->span));
    if (status == RUST_TYPE_PARAM_REWRITE) return state.failure;
    return rf_ok(result);
}

static StrView where_left(const RfCtx *context, StrView binder, StrView type, bool equality) {
    Str out = STR_INIT;
    rust_format_where_left(&out, binder, type, type_bound_colon(context), equality);
    return rf_take_str(&out);
}

RfResult rf_rewrite_where_predicate(const RfCtx *context, const WherePredicate *x, RfShape shape) {
    StrView attrs_str;
    RF_TRY(attrs_str, rf_rewrite_attrs(context, &x->attrs, shape));
    StrView pred_str = SV_LIT("");
    switch (x->kind) {
    case WherePredicate_Bound: {
        StrView type_str;
        RF_TRY(type_str, rf_rewrite_ty(context, x->bounded_ty, shape));
        RfOpt binder = rf_rewrite_bound_params(context, shape, &x->bound_generic_params);
        StrView lhs = where_left(context, binder.has ? present(binder.v) : sv_make(NULL, 0), type_str, false);
        RfRwNode rhs = rf_rw_bounds(&x->bounds, bounds_span(&x->bounds));
        RfRhsAssignKind kind = rf_rhs_bounds();
        StrView r;
        RF_TRY(r, rf_rewrite_assign_rhs(context, lhs, &rhs, &kind, shape));
        pred_str = r;
        break;
    }
    case WherePredicate_Region: {
        StrView r;
        RF_TRY(r, rewrite_bounded_lifetime(&x->lifetime, &x->bounds, x->span, context, shape));
        pred_str = r;
        break;
    }
    case WherePredicate_Eq: {
        StrView lhs;
        RF_TRY(lhs, rf_rewrite_ty(context, x->lhs_ty, shape));
        StrView lhs_ty_str = where_left(context, sv_make(NULL, 0), lhs, true);
        RfRwNode rhs = rf_rw_ty(x->rhs_ty);
        RfRhsAssignKind kind = rf_rhs_ty();
        StrView r;
        RF_TRY(r, rf_rewrite_assign_rhs(context, lhs_ty_str, &rhs, &kind, shape));
        pred_str = r;
        break;
    }
    }

    const Attribute *last_attr = x->attrs.len == 0 ? NULL : &x->attrs.items[x->attrs.len - 1];
    if (last_attr) {
        Span gap = rf_mk_sp(last_attr->span.hi, x->span.lo);
        if (rf_contains_comment(rf_ctx_snippet(context, gap))) {
            RfShape s = shape;
            size_t iaw = rf_config_inline_attribute_width(context->config);
            s.width = shape.width < iaw ? shape.width : iaw;
            return rf_combine_strs_with_missing_comments(context, attrs_str, pred_str, gap, s,
                                                         !last_attr->is_doc_comment);
        }
    }
    StrView indent = rf_indent_to_string_with_newline(shape.indent, context->config);
    Str out = STR_INIT;
    rust_format_where_attach(&out, attrs_str, pred_str, indent, x->attrs.len,
                             rf_config_inline_attribute_width(context->config),
                             last_attr && last_attr->is_doc_comment);
    return rf_ok(rf_take_str(&out));
}

RfResult rf_rewrite_generic_arg(const RfCtx *ctx, const GenericArg *x, RfShape shape) {
    switch (x->kind) {
    case GenericArg_Lifetime: return rf_rewrite_lifetime(ctx, &x->lifetime, shape);
    case GenericArg_Type: return rf_rewrite_ty(ctx, x->ty, shape);
    case GenericArg_Const: return rf_rewrite_anon_const(ctx, &x->konst, shape);
    }
    return rf_err_unknown();
}

RfResult rf_rewrite_anon_const(const RfCtx *ctx, const AnonConst *x, RfShape shape) {
    return rf_format_expr(x->value, RF_EXPR_TYPE_SUB_EXPRESSION, ctx, shape);
}

RfResult rf_rewrite_lifetime(const RfCtx *ctx, const Lifetime *x, RfShape shape) {
    (void)shape;
    return rf_ok(rf_ctx_snippet(ctx, x->ident.span));
}

RfResult rf_rewrite_generic_bound(const RfCtx *context, const GenericBound *x, RfShape shape) {
    switch (x->kind) {
    case GenericBound_Trait: {
        StrView snippet = rf_ctx_snippet(context, bound_span(x));
        bool has_paren = rf_starts_with(snippet, SV_LIT("(")) && rf_ends_with(snippet, SV_LIT(")"));
        StrView s;
        RF_TRY(s, rf_rewrite_poly_trait_ref(context, &x->trait, shape));
        if (has_paren) return rf_ok(rf_concat3(SV_LIT("("), s, SV_LIT(")")));
        return rf_ok(s);
    }
    case GenericBound_Use: {
        RfRwNodeVec args = {NULL, 0, 0};
        for (size_t i = 0; i < x->use_args.len; i++) rf_push(&args, rf_rw_precise_capturing_arg(&x->use_args.items[i]));
        return rf_rewrite_with_angle_brackets(context, SV_LIT("use"), &args, shape, x->use_span);
    }
    case GenericBound_Outlives: return rf_rewrite_lifetime(context, &x->lifetime, shape);
    }
    return rf_err_unknown();
}

RfResult rf_rewrite_generic_bounds(const RfCtx *context, const GenericBounds *x, RfShape shape) {
    if (x->len == 0) return rf_ok(SV_LIT(""));
    return join_bounds(context, shape, x, true);
}

typedef struct {
    const RfCtx *rewrite;
    const GenericParam *param;
    RfResult result;
} ParamCtx;

static bool param_rewrite(void *data, uint8_t part, RustFormatShape next, Str *text) {
    ParamCtx *c = data;
    RfShape inner = shape_from_c(next);
    switch (part) {
    case RUST_TYPE_PARAM_CONST_TYPE: c->result = rf_rewrite_ty(c->rewrite, c->param->const_ty, inner); break;
    case RUST_TYPE_PARAM_CONST_DEFAULT:
        c->result = rf_rewrite_anon_const(c->rewrite, c->param->const_default, inner);
        break;
    case RUST_TYPE_PARAM_BOUNDS: c->result = rf_rewrite_generic_bounds(c->rewrite, &c->param->bounds, inner); break;
    case RUST_TYPE_PARAM_TYPE_DEFAULT: c->result = rf_rewrite_ty(c->rewrite, c->param->default_ty, inner); break;
    }
    if (!c->result.ok) return false;
    str_append(text, c->result.v);
    return true;
}

RfResult rf_rewrite_generic_param(const RfCtx *context, const GenericParam *x, RfShape shape) {
    // FIXME: If there are more than one attributes, this will force multiline.
    RfResult attrs_rw = rf_rewrite_attrs(context, &x->attrs, shape);
    StrView result = attrs_rw.ok ? attrs_rw.v : SV_LIT("");
    bool constant = x->kind == GenericParam_Const;
    RustFormatTypeParam input;
    input.name = rf_rewrite_ident(context, &x->ident);
    input.colon = type_bound_colon(context);
    input.constant = constant;
    input.bounds = x->bounds.len != 0;
    input.const_default = constant && x->const_default;
    input.type_default = x->kind == GenericParam_Type && x->default_ty;
    ParamCtx state = {context, x, rf_err_unknown()};
    RustFormatShape source = c_shape(shape);
    Str out = STR_INIT;
    uint8_t status = rust_format_type_param(&out, input, source, param_rewrite, &state);
    StrView param = rf_take_str(&out);
    if (status == RUST_TYPE_PARAM_WIDTH) return rf_err(rf_error_exceeds(shape.width, rf_spanned_generic_param(x)));
    if (status == RUST_TYPE_PARAM_REWRITE) return state.result;

    const Attribute *last_attr = x->attrs.len == 0 ? NULL : &x->attrs.items[x->attrs.len - 1];
    bool doc = last_attr && last_attr->is_doc_comment;
    if (last_attr) {
        uint32_t start = constant ? x->const_span.lo : x->ident.span.lo;
        Span gap = rf_mk_sp(last_attr->span.hi, start);
        if (rf_contains_comment(rf_ctx_snippet(context, gap)))
            return rf_combine_strs_with_missing_comments(context, result, param, gap, shape, !doc);
    }
    StrView indent = doc ? rf_indent_to_string_with_newline(shape.indent, context->config) : SV_LIT("");
    Str out2 = STR_INIT;
    rust_format_type_param_attach(&out2, result, param, indent, doc);
    return rf_ok(rf_take_str(&out2));
}

RfResult rf_rewrite_poly_trait_ref(const RfCtx *context, const PolyTraitRef *x, RfShape shape0) {
    RfOpt binder = rf_rewrite_bound_params(context, shape0, &x->bound_generic_params);
    RustFormatShape shape = c_shape(shape0);
    Str out = STR_INIT;
    bool valid = rust_format_spell_trait_prefix(&out, &shape, binder.has ? present(binder.v) : sv_make(NULL, 0),
                                                (uint8_t)x->modifiers.constness, x->modifiers.async_,
                                                (uint8_t)x->modifiers.polarity);
    StrView prefix = rf_take_str(&out);
    if (!valid) return rf_err(rf_error_exceeds(shape.width, x->span));
    StrView path_str;
    RF_TRY(path_str, rf_rewrite_trait_ref(context, x->trait_ref, shape_from_c(shape)));
    return rf_ok(rf_concat(prefix, path_str));
}

RfResult rf_rewrite_trait_ref(const RfCtx *ctx, const Path *trait_ref, RfShape shape) {
    return rf_rewrite_path(ctx, RF_PATH_CTX_TYPE, NULL, trait_ref, shape);
}

// Ty::Ref / PinnedRef
typedef struct {
    const RfCtx *rewrite;
    const Ty *type;
    RfShape shape;
    RfResult result;
} RefCtx;

static uint32_t ref_after(void *data, StrView token) {
    const RefCtx *c = data;
    return rf_sp_span_after(c->rewrite->snippet_provider, rf_spanned_ty(c->type), token);
}

static bool ref_comment(void *data, uint32_t lo, uint32_t hi) {
    const RefCtx *c = data;
    return rf_contains_comment(rf_ctx_snippet(c->rewrite, rf_mk_sp(lo, hi)));
}

static bool ref_rewrite(void *data, bool lifetime, RustFormatShape next, StrView *out) {
    RefCtx *c = data;
    RfShape inner = shape_from_c(next);
    c->result = lifetime ? rf_rewrite_lifetime(c->rewrite, &c->type->lifetime, inner)
                         : rf_rewrite_ty(c->rewrite, c->type->inner, inner);
    if (!c->result.ok) return false;
    *out = present(c->result.v);
    return true;
}

static bool ref_combine(void *data, Str *prefix, StrView right, uint32_t lo, uint32_t hi, bool trim_left) {
    RefCtx *c = data;
    StrView left = rf_keep(sv_make(prefix->ptr ? prefix->ptr : "", prefix->len));
    if (trim_left) left = rf_trim_end(left);
    RfResult result =
        rf_combine_strs_with_missing_comments(c->rewrite, left, present(right), rf_mk_sp(lo, hi), c->shape, true);
    if (!result.ok) {
        c->result = result;
        return false;
    }
    str_clear(prefix);
    str_append(prefix, result.v);
    return true;
}

// Ty::Paren / Slice
typedef struct {
    const RfCtx *rewrite;
    const Ty *inner;
    RfResult result;
} DelimCtx;

static bool delim_rewrite(void *data, RustFormatShape next, StrView *rendered) {
    DelimCtx *c = data;
    c->result = rf_rewrite_ty(c->rewrite, c->inner, shape_from_c(next));
    if (!c->result.ok) return false;
    *rendered = present(c->result.v);
    return true;
}

static RfResult rewrite_ty_inner(const RfCtx *context, const Ty *x, RfShape shape) {
    switch (x->kind) {
    case RUST_AST_TY_TraitObject: {
        // we have to consider 'dyn' keyword is used or not!!!
        RfShape s = shape;
        StrView prefix = SV_LIT("");
        if (x->dyn_syntax) {
            RfOptShape s2 = rf_shape_offset_left(shape, 4);
            if (!s2.has) return rf_err(rf_shape_exceeds(shape, rf_spanned_ty(x)));
            s = s2.v;
            prefix = SV_LIT("dyn ");
        }
        StrView res;
        RF_TRY(res, rf_rewrite_generic_bounds(context, &x->bounds, s));
        // We may have falsely removed a trailing `+` inside macro call.
        if (rf_ctx_inside_macro(context) && x->bounds.len == 1 &&
            rf_ends_with(rf_ctx_snippet(context, x->span), SV_LIT("+")) && !rf_ends_with(res, SV_LIT("+"))) {
            res = rf_concat(res, SV_LIT("+"));
        }
        return rf_ok(rf_concat(prefix, res));
    }
    case RUST_AST_TY_Ptr: {
        StrView prefix = sv_from_cstr(rust_format_type_pointer_prefix(x->mutbl == Mutability_Mut));
        RfRwNode inner = rf_rw_ty(x->inner);
        return rf_rewrite_unary_prefix(context, prefix, &inner, shape);
    }
    case RUST_AST_TY_Ref:
    case RUST_AST_TY_PinnedRef: {
        RefCtx state = {context, x, shape, rf_err_unknown()};
        static const RustFormatTypeRefOps ops = {ref_after, ref_comment, ref_rewrite, ref_combine};
        RustFormatTypeRef ref;
        ref.lifetime_lo = x->lifetime.ident.span.lo;
        ref.lifetime_hi = x->lifetime.ident.span.hi;
        ref.inner_lo = x->inner->span.lo;
        ref.lifetime = x->has_lifetime;
        ref.pinned = x->kind == RUST_AST_TY_PinnedRef;
        ref.mut = x->mutbl == Mutability_Mut;
        RustFormatShape source = c_shape(shape);
        Str out = STR_INIT;
        uint8_t status = rust_format_type_ref(&out, ref, source, &ops, &state);
        StrView result = rf_take_str(&out);
        if (status == RUST_TYPE_PARAM_WIDTH) return rf_err(rf_error_exceeds(shape.width, rf_spanned_ty(x)));
        if (status == RUST_TYPE_PARAM_REWRITE) return state.result;
        return rf_ok(result);
    }
    // FIXME: we drop any comments here, even though it's a silly place to put
    // comments.
    case RUST_AST_TY_Paren:
    case RUST_AST_TY_Slice: {
        DelimCtx state = {context, x->inner, rf_err_unknown()};
        RustFormatShape source = c_shape(shape);
        Str out = STR_INIT;
        uint8_t status = rust_format_type_delimited(&out, source, x->kind == RUST_AST_TY_Slice,
                                                    rf_config_style_edition(context->config) <= RF_STYLE_2021,
                                                    rf_config_max_width(context->config),
                                                    rf_config_tab_spaces(context->config), delim_rewrite, &state);
        StrView result = rf_take_str(&out);
        if (status == RUST_TYPE_PARAM_WIDTH) return rf_err(rf_error_exceeds(shape.width, rf_spanned_ty(x)));
        if (status == RUST_TYPE_PARAM_REWRITE) return state.result;
        return rf_ok(result);
    }
    case RUST_AST_TY_Tup: {
        RfRwNodeVec items = {NULL, 0, 0};
        for (size_t i = 0; i < x->elems.len; i++) rf_push(&items, rf_rw_ty(x->elems.items[i]));
        return rf_rewrite_tuple(context, &items, x->span, shape, x->elems.len == 1);
    }
    case RUST_AST_TY_Path: return rf_rewrite_path(context, RF_PATH_CTX_TYPE, x->qself, x->path, shape);
    case RUST_AST_TY_Array: {
        RfRwNode lhs = rf_rw_ty(x->inner);
        RfRwNode rhs = rf_rw_expr(x->len.value);
        return rf_rewrite_pair(&lhs, &rhs, rf_pair_parts(SV_LIT("["), SV_LIT("; "), SV_LIT("]")), context, shape,
                               RF_SEP_PLACE_BACK);
    }
    case RUST_AST_TY_Infer:
        if (shape.width >= 1) return rf_ok(SV_LIT("_"));
        return rf_err(rf_error_exceeds(shape.width, rf_spanned_ty(x)));
    case RUST_AST_TY_FnPtr: return rewrite_fn_ptr(x->fn_ptr, x->span, context, shape);
    case RUST_AST_TY_Never: return rf_ok(SV_LIT("!"));
    case RUST_AST_TY_MacCall: return rf_rewrite_macro(x->mac, context, shape, RF_MACRO_POS_EXPRESSION, x->span);
    case RUST_AST_TY_ImplicitSelf: return rf_ok(SV_LIT(""));
    case RUST_AST_TY_ImplTrait: {
        // Empty trait is not a parser error.
        if (x->bounds.len == 0) return rf_ok(SV_LIT("impl"));
        RfResult rw = rf_err_unknown();
        if (rf_config_style_edition(context->config) <= RF_STYLE_2021) {
            rw = rf_rewrite_generic_bounds(context, &x->bounds, shape);
        } else if (rf_config_style_edition(context->config) == RF_STYLE_2024) {
            rw = join_bounds(context, shape, &x->bounds, false);
        } else {
            size_t offset = 5;  // "impl ".len()
            RfOptShape s = rf_shape_offset_left(shape, offset);
            if (!s.has) return rf_err(rf_shape_exceeds(shape, rf_spanned_ty(x)));
            rw = join_bounds(context, s.v, &x->bounds, false);
        }
        if (!rw.ok) return rf_err(rw.err);
        Str out = STR_INIT;
        rust_format_spell_impl_trait(&out, rw.v);
        return rf_ok(rf_take_str(&out));
    }
    case RUST_AST_TY_CVarArgs: return rf_ok(SV_LIT("..."));
    case RUST_AST_TY_Dummy:
    case RUST_AST_TY_Err: return rf_ok(rf_ctx_snippet(context, x->span));
    // TyKind::Typeof is gone from rustc 1.97's AST (rustc rejects `typeof`); kept verbatim like Err.
    case RUST_AST_TY_Typeof: return rf_ok(rf_ctx_snippet(context, x->span));
    case RUST_AST_TY_Pat: {
        StrView ty;
        RF_TRY(ty, rf_rewrite_ty(context, x->inner, shape));
        StrView pat;
        RF_TRY(pat, rf_rewrite_ty_pat(context, x->pat, shape));
        return rf_ok(rf_concat3(ty, SV_LIT(" is "), pat));
    }
    case RUST_AST_TY_FieldOf: {
        StrView ty;
        RF_TRY(ty, rf_rewrite_ty(context, x->inner, shape));
        Str out = STR_INIT;
        rust_format_spell_field_type(&out, ty, x->has_variant ? present(x->variant.name) : sv_make(NULL, 0),
                                     x->has_variant && x->variant.raw, x->field.name, x->field.raw);
        return rf_ok(rf_take_str(&out));
    }
    case RUST_AST_TY_UnsafeBinder: {
        RfOpt lifetimes = x->generic_params.len == 0 ? rf_some(SV_LIT(""))
                                                     : rf_rewrite_bound_params(context, shape, &x->generic_params);
        Str out = STR_INIT;
        if (lifetimes.has) rust_format_spell_type_binder(&out, true, present(lifetimes.v));
        StrView result = rf_take_str(&out);

        // use_block_indent(): offset_left.
        RfOptShape inner_ty_shape = rf_shape_offset_left(shape, result.len);
        if (!inner_ty_shape.has) return rf_err(rf_shape_exceeds(shape, rf_spanned_ty(x)));

        StrView rewrite;
        RF_TRY(rewrite, rf_rewrite_ty(context, x->inner, inner_ty_shape.v));
        return rf_ok(rf_concat(result, rewrite));
    }
    }
    return rf_err_unknown();
}

RfResult rf_rewrite_ty(const RfCtx *context, const Ty *x, RfShape shape) {
    rf_depth_enter(context->state);
    RfResult r = rewrite_ty_inner(context, x, shape);
    rf_depth_leave(context->state);
    return r;
}

RfResult rf_rewrite_ty_pat(const RfCtx *context, const TyPat *x, RfShape shape) {
    switch (x->kind) {
    case TyPat_Range:
        return rf_rewrite_range_pat(context, shape, x->start ? x->start->value : NULL, x->end ? x->end->value : NULL,
                                    x->range_end, x->range_end_span, x->span);
    case TyPat_Or: {
        bool first = true;
        RfBuf s = RF_BUF_INIT;
        for (size_t i = 0; i < x->alts.len; i++) {
            if (first) {
                first = false;
            } else {
                rf_buf_push(&s, SV_LIT(" | "));
            }
            StrView v;
            RF_TRY(v, rf_rewrite_ty_pat(context, x->alts.items[i], shape));
            rf_buf_push(&s, v);
        }
        return rf_ok(rf_buf_view(&s));
    }
    case TyPat_NotNull:
    case TyPat_Err: return rf_err_unknown();
    }
    return rf_err_unknown();
}

const GenericBounds *rf_opaque_ty(const Ty *ty) {
    if (ty && ty->kind == RUST_AST_TY_ImplTrait) return &ty->bounds;
    return NULL;
}

bool rf_can_be_overflowed_type(const RfCtx *context, const Ty *ty, size_t len) {
    switch (ty->kind) {
    case RUST_AST_TY_Tup: return rf_ctx_use_block_indent(context) && len == 1;
    case RUST_AST_TY_Ref:
    case RUST_AST_TY_PinnedRef:
    case RUST_AST_TY_Ptr: return rf_can_be_overflowed_type(context, ty->inner, len);
    default: return false;
    }
}

/// Returns `None` if there is no `GenericParam` in the list
RfOpt rf_rewrite_bound_params(const RfCtx *context, RfShape shape, const GenericParamPtrVec *params) {
    StrViewVec strs = {NULL, 0, 0};
    for (size_t i = 0; i < params->len; i++) {
        RfOpt r = rf_opt(rf_rewrite_generic_param(context, params->items[i], shape));
        if (!r.has) return rf_none();
        rf_push(&strs, r.v);
    }
    StrView result = rf_join(&strs, SV_LIT(", "));
    if (result.len == 0) return rf_none();
    return rf_some(result);
}
