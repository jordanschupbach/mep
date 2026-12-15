// rust_format_patterns.cpp -- rustfmt's patterns.rs
// Ported from rustfmt (rust-lang/rust 1.97.1 src/tools/rustfmt, MIT OR Apache-2.0).
// See rust_format_internal.h for the conventions.
#include "rust_format_internal.h"
#include "rust_format_pattern_core.h"

namespace rustfmt {

namespace {

// `expr?` on a RewriteResult: binds the string or returns the error.
#define PAT_TRY(var, expr)                                 \
    auto var##_res_ = (expr);                              \
    if (!var##_res_) return Err(var##_res_.error());       \
    std::string var = std::move(*var##_res_)

// `shape.<op>(n, span)?` on the Result<Shape, ExceedsMaxWidthError> forms.
#define PAT_TRY_SHAPE(var, base, call, sp)                              \
    std::optional<Shape> var##_opt_ = (base).call;                      \
    if (!var##_opt_) return Err(RewriteError::exceeds((base).width, sp)); \
    Shape var = *var##_opt_

// rustc's Span::new (mk_sp): swaps lo and hi when lo > hi.
Span sp_new(uint32_t lo, uint32_t hi) { return lo > hi ? Span(hi, lo) : Span(lo, hi); }

RustFormatPatternView pattern_view(const void* opaque) {
    const auto& pat = *static_cast<const rust::Pat*>(opaque);
    const rust::Expr* expr = pat.kind == rust::PatKind::Expr ? pat.expr : nullptr;
    return {pat.sub, expr, pat.elems.size(), pat.path ? pat.path->segments.size() : 0,
            pat.span.lo, expr ? expr->span.lo : 0, static_cast<RustAstPatKind>(pat.kind),
            expr ? static_cast<RustAstExprKind>(expr->kind) : static_cast<RustAstExprKind>(RUST_AST_EXPR_Err),
            expr && expr->lhs ? static_cast<RustAstExprKind>(expr->lhs->kind)
                              : static_cast<RustAstExprKind>(RUST_AST_EXPR_Err),
            expr && expr->unop == rust::UnOp::Neg};
}

StrView pattern_text(std::string_view text) { return sv_make(text.data(), text.size()); }

std::string take_pattern_text(Str& out) {
    std::string result(out.ptr ? out.ptr : "", out.len);
    str_free(&out);
    return result;
}

bool tuple_pat_field_is_dotdot(const TuplePatField& f) {
    if (!f.dotdot) return f.pat->kind == rust::PatKind::Rest;
    return true;
}

RewriteResult rewrite_struct_pat(const rust::QSelf* qself, const rust::Path* path,
                                 const std::vector<rust::PatField>& fields, bool ellipsis, Span span,
                                 const RewriteContext& context, Shape shape) {
    // 2 =  ` {`
    PAT_TRY_SHAPE(path_shape, shape, sub_width(2), span);
    PAT_TRY(path_str, rewrite_path(context, PathContext::Expr, qself, path, path_shape));

    if (fields.empty() && !ellipsis) {
        return path_str + " {}";
    }

    std::string_view ellipsis_str = ellipsis ? ", .." : "";
    std::string_view terminator = ellipsis ? ".." : "}";

    // 3 = ` { `, 2 = ` }`.
    auto shapes = struct_lit_shape(shape, context, path_str.size() + 3, ellipsis_str.size() + 2);
    if (!shapes) return Err(RewriteError::exceeds(shape.width, span));
    std::optional<Shape> h_shape = shapes->first;
    Shape v_shape = shapes->second;

    std::vector<ListItem> item_vec = itemize_list(
        *context.snippet_provider, fields.size(), terminator, ",",
        [&](size_t i) {
            const rust::PatField& f = fields[i];
            return f.attrs.empty() ? f.span.lo : f.attrs.front().span.lo;
        },
        [&](size_t i) { return fields[i].span.hi; },
        [&](size_t i) { return rewrite_result(context, &fields[i], v_shape); },
        context.snippet_provider->span_after(span, "{"), span.hi, false);

    DefinitiveListTactic tactic = struct_lit_tactic(h_shape, context, item_vec);
    Shape nested_shape = shape_for_tactic(tactic, h_shape, v_shape);
    ListFormatting fmt = struct_lit_formatting(nested_shape, tactic, context, false);

    PAT_TRY(fields_str, write_list(item_vec, fmt));
    size_t one_line_width = h_shape ? h_shape->width : 0;

    if (ellipsis) {
        std::string indent = nested_shape.indent.to_string(*context.config);
        Str out = STR_INIT;
        rust_format_pattern_rest(&out, pattern_text(fields_str), pattern_text(indent), one_line_width,
                                 fmt.needs_trailing_separator());
        fields_str = take_pattern_text(out);
    }

    // ast::Pat doesn't have attrs so use &[]
    static const rust::AttrVec kNoAttrs;
    PAT_TRY(wrapped, wrap_struct_field(context, kNoAttrs, fields_str, shape, v_shape, one_line_width));
    return path_str + " {" + wrapped + "}";
}

size_t count_wildcard_suffix_len(const RewriteContext& context, const std::vector<TuplePatField>& patterns,
                                 Span span, Shape shape) {
    size_t suffix_len = 0;

    std::vector<ListItem> items = itemize_list(
        *context.snippet_provider, patterns.size(), ")", ",", [&](size_t i) { return spanned(&patterns[i]).lo; },
        [&](size_t i) { return spanned(&patterns[i]).hi; },
        [&](size_t i) { return rewrite_result(context, &patterns[i], shape); },
        context.snippet_provider->span_after(span, "("), span.hi - 1, false);

    for (size_t k = items.size(); k-- > 0;) {
        const ListItem& item = items[k];
        if (!(item.item.ok() && *item.item == "_")) break;
        suffix_len += 1;

        if (item.has_comment()) break;
    }

    return suffix_len;
}

RewriteResult rewrite_tuple_pat(const std::vector<rust::Pat*>& pats, Opt path_str, Span span,
                                const RewriteContext& context, Shape shape) {
    if (pats.empty()) {
        return path_str.value_or(std::string()) + "()";
    }
    std::vector<TuplePatField> pat_vec;
    pat_vec.reserve(pats.size());
    for (const rust::Pat* p : pats) pat_vec.push_back(TuplePatField{p, false, Span()});

    size_t wildcard_suffix_len = count_wildcard_suffix_len(context, pat_vec, span, shape);
    // non-default config: condense_wildcard_suffixes (only taken when it is true and
    // wildcard_suffix_len >= 2).
    (void)wildcard_suffix_len;

    bool is_last_pat_dotdot = !pat_vec.empty() && tuple_pat_field_is_dotdot(pat_vec.back());
    bool add_comma = rust_format_tuple_pattern_comma(pat_vec.size(), path_str.has_value(), is_last_pat_dotdot);
    std::string path = path_str.value_or(std::string());

    std::vector<OverflowableItem> items;
    items.reserve(pat_vec.size());
    for (const TuplePatField& f : pat_vec) items.push_back(RwNode::of(&f));
    return rewrite_with_parens(context, path, items, shape, span, context.config->max_width(),
                               add_comma ? std::optional<SeparatorTactic>(SeparatorTactic::Always) : std::nullopt);
}

RewriteResult rewrite_ident_pat(const RewriteContext& context, const rust::Pat* self, Shape shape) {
    std::string_view mut_prefix = trim(format_mutability(self->mutbl));

    std::string_view ref_kw, pin_infix, mut_infix;
    if (self->by_ref) {
        auto pm = format_pinnedness_and_mutability(self->pinned, self->by_ref_mutbl);
        ref_kw = "ref";
        pin_infix = trim(pm.first);
        mut_infix = trim(pm.second);
    }
    std::string_view id_str = rewrite_ident(context, self->ident);
    struct Context {
        const RewriteContext& rewrite;
        const rust::Pat* sub;
        Shape shape;
        RewriteResult failure;
        std::vector<std::string> text;

        bool save(RewriteResult result, StrView* out) {
            if (!result) {
                failure = std::move(result);
                return false;
            }
            text.push_back(std::move(*result));
            *out = pattern_text(text.back());
            return true;
        }
    } state{context, self->sub, shape, Err(RewriteError::unknown()), {}};
    state.text.reserve(7); // At most one subpattern rewrite and six combinations.
    static constexpr RustFormatBindingOps ops{
        [](void* data, uint32_t lo, uint32_t hi, StrView token, bool after) {
            const auto& provider = *static_cast<Context*>(data)->rewrite.snippet_provider;
            Span span = sp_new(lo, hi);
            std::string_view needle(token.ptr, token.len);
            return after ? provider.span_after(span, needle) : provider.span_before(span, needle);
        },
        [](void* data, size_t width, StrView* out) {
            auto& c = *static_cast<Context*>(data);
            return c.save(rewrite_result(c.rewrite, c.sub, Shape::legacy(width, c.shape.indent)), out);
        },
        [](void* data, StrView left, StrView right, uint32_t lo, uint32_t hi, StrView* out) {
            auto& c = *static_cast<Context*>(data);
            return c.save(combine_strs_with_missing_comments(
                c.rewrite, {left.ptr ? left.ptr : "", left.len}, {right.ptr ? right.ptr : "", right.len},
                sp_new(lo, hi), c.shape, true), out);
        },
    };
    RustFormatBinding binding{
        self->span.lo, self->span.hi, self->ident.span.lo, self->ident.span.hi,
        self->sub ? self->sub->span.lo : 0, pattern_text(mut_prefix), pattern_text(ref_kw),
        pattern_text(pin_infix), pattern_text(mut_infix), pattern_text(id_str), shape.width, self->sub != nullptr,
    };
    StrView output;
    switch (rust_format_rewrite_binding(binding, &ops, &state, &output)) {
    case RUST_BINDING_OK: return std::string(output.ptr, output.len);
    case RUST_BINDING_WIDTH: return Err(RewriteError::exceeds(shape.width, spanned(self->sub)));
    case RUST_BINDING_PIN: panic("pin_infix necessarily follows a ref", self->span.lo);
    case RUST_BINDING_REF_MUT: panic("mut_infix necessarily follows a pin or ref", self->span.lo);
    default: return std::move(state.failure);
    }
}

}  // namespace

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
bool is_short_pattern(const RewriteContext& context, const rust::Pat* pat, std::string_view pat_str) {
    uint32_t offset = 0;
    uint8_t status = rust_format_short_pattern(pat, sv_make(pat_str.data(), pat_str.size()),
        context.config->style_edition() <= StyleEdition::E2024, pattern_view,
        [](const void* node, size_t index) -> const void* {
            return static_cast<const rust::Pat*>(node)->elems[index];
        }, &offset);
    switch (status) {
    case RUST_PATTERN_MISSING: panic("is_short_pattern: PatKind::Missing", offset);
    case RUST_PATTERN_BAD_NEGATED: panic("is_short_pattern: unexpected negated pattern expression", offset);
    case RUST_PATTERN_BAD_EXPR: panic("is_short_pattern: unexpected pattern expression", offset);
    default: return status == RUST_PATTERN_SHORT;
    }
}

Span spanned(const RangeOperand* x) { return x->span; }

RewriteResult rewrite_result(const RewriteContext& ctx, const RangeOperand* x, Shape shape) {
    if (!x->operand) return std::string();
    return rewrite_result(ctx, x->operand, shape);
}

RewriteResult rewrite_result(const RewriteContext& context, const rust::Pat* x, Shape shape) {
    DepthGuard g(*context.state);
    switch (x->kind) {
    case rust::PatKind::Missing: panic("rewrite Pat: PatKind::Missing", x->span.lo);
    case rust::PatKind::Or: {
        std::vector<std::string> pat_strs;
        pat_strs.reserve(x->elems.size());
        for (const rust::Pat* p : x->elems) {
            PAT_TRY(s, rewrite_result(context, p, shape));
            pat_strs.push_back(std::move(s));
        }

        bool use_mixed_layout = true;
        for (size_t i = 0; i < x->elems.size(); i++) {
            if (!is_short_pattern(context, x->elems[i], pat_strs[i])) {
                use_mixed_layout = false;
                break;
            }
        }
        std::vector<ListItem> items;
        items.reserve(pat_strs.size());
        for (std::string& s : pat_strs) items.push_back(ListItem::from_str(std::move(s)));
        DefinitiveListTactic tactic =
            use_mixed_layout ? DefinitiveListTactic::Mixed()
                             : definitive_tactic(items, ListTactic::HorizontalVertical(), Separator::VerticalBar,
                                                 shape.width);
        ListFormatting fmt(shape, *context.config);
        // binop_separator() = Front.
        fmt.tactic(tactic).separator(" |").separator_place(SeparatorPlace::Front).ends_with_newline(false);
        return write_list(items, fmt);
    }
    case rust::PatKind::Box: return rewrite_unary_prefix(context, "box ", RwNode::of(x->sub), shape);
    case rust::PatKind::Ident: return rewrite_ident_pat(context, x, shape);
    case rust::PatKind::Wild:
        if (1 <= shape.width) return std::string("_");
        return Err(RewriteError::exceeds(1, x->span));
    case rust::PatKind::Rest:
        if (1 <= shape.width) return std::string("..");
        return Err(RewriteError::exceeds(1, x->span));
    case rust::PatKind::Never: return Err(RewriteError::unknown());
    case rust::PatKind::Range:
        return rewrite_range_pat(context, shape, x->range_lo, x->range_hi, x->range_end, x->range_end_span, x->span);
    case rust::PatKind::Ref: {
        auto pm = format_pinnedness_and_mutability(x->pinned, x->mutbl);
        std::string prefix = std::string("&") + pm.first + pm.second;
        return rewrite_unary_prefix(context, prefix, RwNode::of(x->sub), shape);
    }
    case rust::PatKind::Tuple: return rewrite_tuple_pat(x->elems, std::nullopt, x->span, context, shape);
    case rust::PatKind::Path: return rewrite_path(context, PathContext::Expr, x->qself, x->path, shape);
    case rust::PatKind::TupleStruct: {
        PAT_TRY(path_str, rewrite_path(context, PathContext::Expr, x->qself, x->path, shape));
        return rewrite_tuple_pat(x->elems, std::move(path_str), x->span, context, shape);
    }
    case rust::PatKind::Expr: return rewrite_result(context, x->expr, shape);
    case rust::PatKind::Slice: {
        if (context.config->style_edition() <= StyleEdition::E2021) {
            std::vector<std::string> rw;
            rw.reserve(x->elems.size());
            for (const rust::Pat* p : x->elems) {
                RewriteResult r = rewrite_result(context, p, shape);
                rw.push_back(r ? *r : std::string(context.snippet(p->span)));
            }
            return "[" + join(rw, ", ") + "]";
        }
        std::vector<OverflowableItem> items;
        items.reserve(x->elems.size());
        for (const rust::Pat* p : x->elems) items.push_back(RwNode::of(p));
        return rewrite_with_square_brackets(context, "", items, shape, x->span, std::nullopt, std::nullopt);
    }
    case rust::PatKind::Struct:
        return rewrite_struct_pat(x->qself, x->path, x->fields, x->rest == rust::Pat::Rest::Rest, x->span, context,
                                  shape);
    case rust::PatKind::MacCall: return rewrite_macro(x->mac, context, shape, MacroPosition::Pat, x->span);
    case rust::PatKind::Paren: {
        PAT_TRY_SHAPE(s1, shape, offset_left(1), x->span);
        PAT_TRY_SHAPE(s2, s1, sub_width(1), x->span);
        PAT_TRY(inner_pat, rewrite_result(context, x->sub, s2));
        return "(" + inner_pat + ")";
    }
    case rust::PatKind::Guard: return std::string(context.snippet(x->span));
    case rust::PatKind::Deref: return Err(RewriteError::unknown());
    case rust::PatKind::Err: return Err(RewriteError::unknown());
    }
    return Err(RewriteError::unknown());
}

RewriteResult rewrite_range_pat(const RewriteContext& context, Shape shape, const rust::Expr* lhs, const rust::Expr* rhs,
                                rust::RangeEndKind end_kind, Span end_span, Span span) {
    static_assert(static_cast<uint8_t>(rust::RangeEndKind::Excluded) == RUST_PATTERN_RANGE_EXCLUDED);
    static_assert(static_cast<uint8_t>(rust::RangeEndKind::IncludedDotDotDot) == RUST_PATTERN_RANGE_DOTS);
    static_assert(static_cast<uint8_t>(rust::RangeEndKind::IncludedDotDotEq) == RUST_PATTERN_RANGE_INCLUDED);
    std::string infix = rust_format_pattern_range_operator(static_cast<uint8_t>(end_kind));
    // non-default config: spaces_around_ranges
    Span lspan = sp_new(span.lo, end_span.lo);  // span.with_hi(end_kind.span.lo())
    Span rspan = sp_new(end_span.hi, span.hi);  // span.with_lo(end_kind.span.hi())
    RangeOperand l{lhs, lspan};
    RangeOperand r{rhs, rspan};
    return rewrite_pair(RwNode::of(&l), RwNode::of(&r), PairParts::infix_(infix), context, shape,
                        SeparatorPlace::Front);
}

RewriteResult rewrite_result(const RewriteContext& context, const rust::PatField* x, Shape shape) {
    uint32_t hi_pos = x->attrs.empty() ? x->pat->span.lo : x->attrs.back().span.hi;

    std::string attrs_str;
    if (!x->attrs.empty()) {
        PAT_TRY(a, rewrite_attrs(context, x->attrs, shape));
        attrs_str = std::move(a);
    }

    PAT_TRY(pat_str, rewrite_result(context, x->pat, shape));
    if (x->is_shorthand) {
        return combine_strs_with_missing_comments(context, attrs_str, pat_str, sp_new(hi_pos, x->pat->span.lo), shape,
                                                  false);
    }
    Shape nested_shape = shape.block_indent(context.config->tab_spaces());
    std::string_view id_str = rewrite_ident(context, x->ident);
    bool inline_field = rust_format_pattern_field_inline(pattern_text(id_str), pattern_text(pat_str), shape.width);
    std::string indent;
    if (!inline_field) {
        PAT_TRY(p2, rewrite_result(context, x->pat, nested_shape));
        pat_str = std::move(p2);
        indent = nested_shape.indent.to_string(*context.config);
    }
    Str out = STR_INIT;
    rust_format_spell_pattern_field(&out, pattern_text(id_str), pattern_text(pat_str), pattern_text(indent),
                                    inline_field);
    std::string pat_and_id_str = take_pattern_text(out);
    return combine_strs_with_missing_comments(context, attrs_str, pat_and_id_str, sp_new(hi_pos, x->pat->span.lo),
                                              nested_shape, false);
}

RewriteResult rewrite_result(const RewriteContext& ctx, const TuplePatField* x, Shape shape) {
    if (x->dotdot) return std::string("..");
    return rewrite_result(ctx, x->pat, shape);
}

Span spanned(const TuplePatField* x) {
    if (x->dotdot) return x->span;
    return spanned(x->pat);
}

bool can_be_overflowed_pat(const RewriteContext& context, const TuplePatField* pat, size_t len) {
    return !pat->dotdot && rust_format_pattern_overflow(pat->pat, len, context.use_block_indent(), pattern_view,
        [](const void* ctx, const void* expr, size_t count) {
            return can_be_overflowed_expr(*static_cast<const RewriteContext*>(ctx),
                                          static_cast<const rust::Expr*>(expr), count);
        }, &context);
}

}  // namespace rustfmt
