// rust_format_types.cpp -- rustfmt's types.rs
// Ported from rustfmt (rust-lang/rust 1.97.1 src/tools/rustfmt, MIT OR Apache-2.0).
// See rust_format_internal.h for the conventions.
#include "rust_format_internal.h"
#include "rust_format_type_core.h"

namespace rustfmt {

namespace {

// `expr?` on a RewriteResult: binds the string or returns the error.
#define TY_TRY(var, expr)                                  \
    auto var##_res_ = (expr);                              \
    if (!var##_res_) return Err(var##_res_.error());       \
    std::string var = std::move(*var##_res_)

// `shape.<op>(n, span)?` on the Result<Shape, ExceedsMaxWidthError> forms.
#define TY_TRY_SHAPE(var, base, call, sp)                               \
    std::optional<Shape> var##_opt_ = (base).call;                      \
    if (!var##_opt_) return Err(RewriteError::exceeds((base).width, sp)); \
    Shape var = *var##_opt_

// `w.checked_sub(n).max_width_error(w, span)?`
#define TY_TRY_BUDGET(var, w, n, sp)                              \
    std::optional<size_t> var##_opt_ = checked_sub((w), (n));      \
    if (!var##_opt_) return Err(RewriteError::exceeds((w), sp));  \
    size_t var = *var##_opt_

// rustc's Span::new (mk_sp): swaps lo and hi when lo > hi.
Span sp_new(uint32_t lo, uint32_t hi) { return lo > hi ? Span(hi, lo) : Span(lo, hi); }

StrView type_text(std::string_view text) { return sv_make(text.data(), text.size()); }

RewriteResult rewrite_generic_args(const rust::GenericArgs* gen_args, const RewriteContext& context, Shape shape,
                                   Span span);
RewriteResult join_bounds(const RewriteContext& context, Shape shape, const rust::GenericBounds& items,
                          bool need_indent);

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
RewriteResult rewrite_segment(PathContext path_context, const rust::PathSegment& segment, uint32_t& span_lo,
                              uint32_t span_hi, const RewriteContext& context, Shape shape0) {
    std::string result;
    result.reserve(128);
    result += rewrite_ident(context, segment.ident);

    size_t ident_len = result.size();
    Span span = sp_new(span_lo, span_hi);
    // use_block_indent() is always true: offset_left (shrink_left is the Visual branch).
    TY_TRY_SHAPE(shape, shape0, offset_left(ident_len), span);

    if (segment.args) {
        TY_TRY(generics_str, rewrite_generic_args(segment.args, context, shape, sp_new(span_lo, span_hi)));
        const rust::GenericArgs& data = *segment.args;
        if (data.kind == rust::GenericArgs::AngleBracketed && !data.args.empty()) {
            // HACK: squeeze out the span between the identifier and the parameters.
            // The hack is required so that we don't remove the separator inside macro calls.
            // This does not work in the presence of comment, hoping that people are
            // sane about where to put their comment.
            auto separator_snippet = context.snippet(sp_new(segment.ident.span.hi, data.span.lo));
            if (rust_format_type_path_separator(path_context == PathContext::Expr, context.inside_macro(),
                                                type_text(separator_snippet))) result += "::";

            // Update position of last bracket.
            span_lo = context.snippet_provider->span_after(sp_new(span_lo, span_hi), "<");
        }
        result += generics_str;
    }

    return result;
}

// ---------------------------------------------------------------------------
// format_function_type (Fn(A) -> B sugar and fn pointers)

// If the return type is multi-lined, then force to use multiple lines for
// arguments as well.
DefinitiveListTactic get_tactics(const std::vector<ListItem>& item_vec, std::string_view output, Shape shape) {
    size_t budget;
    if (!rust_format_type_fn_arg_width(type_text(output), shape.width, &budget))
        return DefinitiveListTactic::Vertical();
    return definitive_tactic(item_vec, ListTactic::HorizontalVertical(), Separator::Comma, budget);
}

template <class T>
RewriteResult format_function_type(const std::vector<T*>& inputs, const rust::FnRetTy& output_ty, bool variadic,
                                   Span span, const RewriteContext& context, Shape shape) {
    RustFormatShape source{shape.width, {shape.indent.block_indent, shape.indent.alignment}, shape.offset};
    RustFormatShape return_shape, arguments;
    if (!rust_format_function_shapes(source, context.config->tab_spaces(), context.config->max_width(),
                                     &return_shape, &arguments))
        return Err(RewriteError::exceeds(shape.width, span));
    auto project = [](RustFormatShape s) {
        return Shape{s.width, Indent(s.indent.block, s.indent.alignment), s.offset};
    };
    std::string output;
    if (output_ty.ty) {
        TY_TRY(type_str, rewrite_result(context, output_ty.ty, project(return_shape)));
        output = " -> " + type_str;
    }

    Shape list_shape = project(arguments);
    std::string inner = list_shape.indent.to_string_with_newline(*context.config);
    std::string outer = shape.block().indent.to_string_with_newline(*context.config);
    bool is_inputs_empty = inputs.empty();
    uint32_t list_lo = context.snippet_provider->span_after(span, "(");
    std::string list_str;
    DefinitiveListTactic tactic;
    if (is_inputs_empty) {
        tactic = get_tactics({}, output, shape);
        uint32_t list_hi = context.snippet_provider->span_before(span, ")");
        std::optional<std::string_view> snip = context.snippet_provider->span_to_snippet(mk_sp(list_lo, list_hi));
        if (!snip) return Err(RewriteError::unknown());
        Str rendered = STR_INIT;
        rust_format_function_empty_args(&rendered, type_text(*snip), type_text(inner), type_text(outer));
        list_str.assign(rendered.ptr ? rendered.ptr : "", rendered.len);
        str_free(&rendered);
    } else {
        std::vector<ListItem> item_vec = itemize_list(
            *context.snippet_provider, inputs.size(), ")", ",",
            [&](size_t i) { return spanned(inputs[i]).lo; },
            [&](size_t i) { return spanned(inputs[i]).hi; },
            [&](size_t i) { return rewrite_result(context, inputs[i], list_shape); },
            list_lo, span.hi, false);

        tactic = get_tactics(item_vec, output, shape);
        // !use_block_indent() is always false; trailing_comma() = Vertical.
        SeparatorTactic trailing_separator = variadic ? SeparatorTactic::Never : SeparatorTactic::Vertical;

        ListFormatting fmt(list_shape, *context.config);
        fmt.tactic(tactic)
            .trailing_separator(trailing_separator)
            .ends_with_newline(tactic.ends_with_newline(context.config->indent_style()))
            .preserve_newline(true);
        TY_TRY(written, write_list(item_vec, fmt));
        list_str = std::move(written);
    }

    bool vertical = tactic != DefinitiveListTactic::Horizontal() && !is_inputs_empty;
    std::string return_indent = list_shape.indent.to_string(*context.config);
    Str rendered = STR_INIT;
    rust_format_spell_function_type(&rendered, type_text(list_str), type_text(output), type_text(inner),
                                    type_text(outer), type_text(return_indent), shape.width, vertical);
    std::string result(rendered.ptr, rendered.len);
    str_free(&rendered);
    return result;
}

const char* type_bound_colon(const RewriteContext& context) { return colon_spaces(*context.config); }

RewriteResult rewrite_generic_args(const rust::GenericArgs* gen_args, const RewriteContext& context, Shape shape,
                                   Span span) {
    switch (gen_args->kind) {
    case rust::GenericArgs::AngleBracketed: {
        if (gen_args->args.empty()) return std::string();
        std::vector<SegmentParam> params;
        params.reserve(gen_args->args.size());
        for (const rust::AngleBracketedArg& a : gen_args->args) params.push_back(SegmentParam::from_generic_arg(a));
        std::vector<OverflowableItem> args;
        args.reserve(params.size());
        for (const SegmentParam& p : params) args.push_back(RwNode::of(&p));
        return rewrite_with_angle_brackets(context, "", args, shape, span);
    }
    case rust::GenericArgs::Parenthesized:
        return format_function_type(gen_args->inputs, gen_args->output, false, gen_args->span, context, shape);
    case rust::GenericArgs::ParenthesizedElided:
        return std::string("(..)");
    }
    return Err(RewriteError::unknown());
}

RewriteResult rewrite_bounded_lifetime(const rust::Lifetime& lt, const rust::GenericBounds& bounds, Span span,
                                       const RewriteContext& context, Shape shape0) {
    TY_TRY(result, rewrite_result(context, &lt, shape0));

    if (bounds.empty()) return result;
    const char* colon = type_bound_colon(context);
    size_t overhead = last_line_width(result) + std::string_view(colon).size();
    TY_TRY_SHAPE(shape, shape0, sub_width(overhead), span);
    TY_TRY(joined, join_bounds(context, shape, bounds, true));
    return result + colon + joined;
}

RewriteResult rewrite_fn_ptr(const rust::FnPtrTy* fn_ptr, Span span, const RewriteContext& context, Shape shape) {
    std::string result;
    result.reserve(128);

    if (Opt lifetime_str = rewrite_bound_params(context, shape, fn_ptr->generic_params)) {
        result += "for<";
        // 6 = "for<> ".len(), 4 = "for<".
        // This doesn't work out so nicely for multiline situation with lots of
        // rightward drift. If that is a problem, we could use the list stuff.
        result += *lifetime_str;
        result += "> ";
    }

    result += format_safety(fn_ptr->safety);

    // force_explicit_abi() is true.
    result += format_extern(context, fn_ptr->ext, context.config->force_explicit_abi());

    result += "fn";

    // use_block_indent(): offset_left (visual_indent + sub_width is the Visual branch).
    TY_TRY_SHAPE(func_ty_shape, shape, offset_left(result.size()), span);

    TY_TRY(rewrite, format_function_type(fn_ptr->decl->inputs, fn_ptr->decl->output, fn_ptr->decl->c_variadic(),
                                         span, context, func_ty_shape));

    result += rewrite;
    return result;
}

bool is_generic_bounds_in_order(const rust::GenericBounds& bounds) {
    return rust_format_bounds_ordered(bounds.size(), [](const void* opaque, size_t index) {
        return (*static_cast<const rust::GenericBounds*>(opaque))[index].kind == rust::GenericBound::Outlives;
    }, &bounds);
}

bool is_bound_extendable(std::string_view text, const rust::GenericBound& bound) {
    return rust_format_bound_extendable(type_text(text), bound.kind == rust::GenericBound::Outlives);
}

// Whether a GenericBound item is a PathSegment segment that includes internal array
// that contains more than one item
bool is_item_with_multi_items_array(const rust::GenericBound& item) {
    switch (item.kind) {
    case rust::GenericBound::Trait: {
        const std::vector<rust::PathSegment>& segments = item.trait.trait_ref->segments;
        if (segments.size() > 1) return true;
        if (segments.empty()) panic("join_bounds: empty trait path", item.span().lo);
        if (const rust::GenericArgs* args_in = segments[0].args) {
            return args_in->kind == rust::GenericArgs::AngleBracketed && args_in->args.size() > 1;
        }
        return false;
    }
    case rust::GenericBound::Use: return item.use_args.size() > 1;
    default: return false;
    }
}

RewriteResult join_bounds_inner(const RewriteContext& context, Shape shape0, const rust::GenericBounds& items,
                                bool need_indent, bool force_newline) {
    bool generic_bounds_in_order = is_generic_bounds_in_order(items);

    // try_fold state: (strs, prev_trailing_span, prev_extendable)
    std::string strs;
    std::optional<Span> prev_trailing_span;
    bool prev_extendable = false;
    for (size_t i = 0; i < items.size(); i++) {
        const rust::GenericBound& item = items[i];
        std::optional<Span> trailing_span;
        if (i < items.size() - 1) {
            uint32_t hi =
                context.snippet_provider->span_before(sp_new(items[i + 1].span().lo, item.span().hi), "+");
            trailing_span = sp_new(item.span().hi, hi);
        }
        std::optional<Span> leading_span;
        bool has_leading_comment = false;
        if (i > 0) {
            uint32_t lo =
                context.snippet_provider->span_after(sp_new(items[i - 1].span().hi, item.span().lo), "+");
            Span span = sp_new(lo, item.span().lo);
            bool has_comments = contains_comment(context.snippet(span));
            leading_span = sp_new(lo, item.span().lo);
            has_leading_comment = has_comments;
        }
        bool prev_has_trailing_comment = prev_trailing_span ? contains_comment(context.snippet(*prev_trailing_span)) : false;

        Shape shape = (need_indent && force_newline)
                          ? shape0.block_indent(context.config->tab_spaces()).with_max_width(*context.config)
                          : shape0;
        bool wrap = force_newline && (!prev_extendable || !generic_bounds_in_order);
        std::string indent = wrap ? shape.indent.to_string_with_newline(*context.config) : std::string();
        Str spacing = STR_INIT;
        rust_format_bound_joiner(&spacing, type_text(indent), wrap, has_leading_comment, prev_has_trailing_comment);
        std::string joiner(spacing.ptr, spacing.len);
        str_free(&spacing);

        bool extendable;
        std::string trailing_str;
        if (i == 0) {
            TY_TRY(bound_str, rewrite_result(context, &item, shape));
            extendable = is_bound_extendable(bound_str, item);
            trailing_str = std::move(bound_str);
        } else {
            TY_TRY(bound_str, rewrite_result(context, &item, shape));
            if (leading_span && has_leading_comment) {
                extendable = is_bound_extendable(bound_str, item);
                TY_TRY(combined, combine_strs_with_missing_comments(context, joiner, bound_str, *leading_span,
                                                                    shape, true));
                trailing_str = std::move(combined);
            } else {
                extendable = is_bound_extendable(bound_str, item);
                trailing_str = std::string(joiner) + bound_str;
            }
        }
        if (prev_trailing_span && prev_has_trailing_comment) {
            TY_TRY(v, combine_strs_with_missing_comments(context, strs, trailing_str, *prev_trailing_span, shape,
                                                         true));
            strs = std::move(v);
        } else {
            strs += trailing_str;
        }
        prev_trailing_span = trailing_span;
        prev_extendable = extendable;
    }

    bool legacy = context.config->style_edition() <= StyleEdition::E2021;
    bool retry = rust_format_bound_retry(type_text(strs), shape0.width, items.size(), force_newline, legacy);
    if (retry && (items.size() > 1 || is_item_with_multi_items_array(items[0])))
        return join_bounds_inner(context, shape0, items, need_indent, true);
    return strs;
}

RewriteResult join_bounds(const RewriteContext& context, Shape shape, const rust::GenericBounds& items,
                          bool need_indent) {
    return join_bounds_inner(context, shape, items, need_indent, false);
}

Span bounds_span(const rust::GenericBounds& b) {
    if (b.empty()) return Span();
    return Span(b.front().span().lo, b.back().span().hi);
}

}  // namespace

// ---------------------------------------------------------------------------
// rewrite_path

// Does not wrap on simple segments.
RewriteResult rewrite_path(const RewriteContext& context, PathContext path_context, const rust::QSelf* qself,
                           const rust::Path* path, Shape shape) {
    struct Context {
        const RewriteContext& rewrite;
        const rust::Path& path;
        const rust::QSelf* qself;
        PathContext path_context;
        RewriteResult failure;

        bool append(RewriteResult result, Str* out) {
            if (!result) {
                failure = std::move(result);
                return false;
            }
            str_append(out, type_text(*result));
            return true;
        }
    } state{context, *path, qself, path_context, Err(RewriteError::unknown())};
    static constexpr RustFormatTypePathOps ops{
        [](const void* data, size_t index) {
            return static_cast<const Context*>(data)->path.segments[index].ident.name == "{{root}}";
        },
        [](void* data, size_t index, bool trait, RustFormatShape c_shape, uint32_t* lo, Str* out) {
            auto& c = *static_cast<Context*>(data);
            Shape inner{c_shape.width, Indent(c_shape.indent.block, c_shape.indent.alignment), c_shape.offset};
            return c.append(rewrite_segment(trait ? PathContext::Type : c.path_context, c.path.segments[index],
                                            *lo, c.path.span.hi, c.rewrite, inner), out);
        },
        [](void* data, RustFormatShape c_shape, Str* out) {
            auto& c = *static_cast<Context*>(data);
            Shape inner{c_shape.width, Indent(c_shape.indent.block, c_shape.indent.alignment), c_shape.offset};
            return c.append(rewrite_result(c.rewrite, c.qself->ty, inner), out);
        },
    };
    RustFormatShape source{shape.width, {shape.indent.block_indent, shape.indent.alignment}, shape.offset};
    RustFormatTypePath input{path->segments.size(), qself ? qself->position : 0, path->span.lo,
                             qself ? qself->ty->span.hi : 0, path_is_global(path), qself != nullptr,
                             path_context == PathContext::Import};
    Str out = STR_INIT;
    size_t failure_width;
    uint32_t failure_lo;
    uint8_t status = rust_format_type_path(&out, input, source, &ops, &state, &failure_width, &failure_lo);
    std::string result(out.ptr ? out.ptr : "", out.len);
    str_free(&out);
    if (status == RUST_TYPE_PATH_WIDTH)
        return Err(RewriteError::exceeds(failure_width, sp_new(failure_lo, path->span.hi)));
    if (status == RUST_TYPE_PATH_REWRITE) return std::move(state.failure);
    return result;
}

// ---------------------------------------------------------------------------
// SegmentParam

SegmentParam SegmentParam::from_generic_arg(const rust::AngleBracketedArg& arg) {
    SegmentParam p;
    if (arg.is_constraint) {
        p.kind = Binding;
        p.binding = arg.constraint;
        return p;
    }
    switch (arg.arg.kind) {
    case rust::GenericArg::Lifetime:
        p.kind = LifeTime;
        p.lifetime = &arg.arg.lifetime;
        break;
    case rust::GenericArg::Type:
        p.kind = Type;
        p.ty = arg.arg.ty;
        break;
    case rust::GenericArg::Const:
        p.kind = Const;
        p.konst = &arg.arg.konst;
        break;
    }
    return p;
}

Span spanned(const SegmentParam* x) {
    switch (x->kind) {
    case SegmentParam::Const: return x->konst->value->span;
    case SegmentParam::LifeTime: return x->lifetime->ident.span;
    case SegmentParam::Type: return x->ty->span;
    case SegmentParam::Binding: return x->binding->span;
    }
    return Span();
}

RewriteResult rewrite_result(const RewriteContext& ctx, const SegmentParam* x, Shape shape) {
    switch (x->kind) {
    case SegmentParam::Const: return rewrite_result(ctx, x->konst, shape);
    case SegmentParam::LifeTime: return rewrite_result(ctx, x->lifetime, shape);
    case SegmentParam::Type: return rewrite_result(ctx, x->ty, shape);
    case SegmentParam::Binding: return rewrite_result(ctx, x->binding, shape);
    }
    return Err(RewriteError::unknown());
}

RewriteResult rewrite_result(const RewriteContext& ctx, const rust::PreciseCapturingArg* x, Shape shape) {
    if (x->is_lifetime) return rewrite_result(ctx, &x->lifetime, shape);
    return rewrite_path(ctx, PathContext::Type, nullptr, x->path, shape);
}

RewriteResult rewrite_result(const RewriteContext& context, const rust::AssocItemConstraint* x, Shape shape) {
    struct Context {
        const RewriteContext& rewrite;
        const rust::AssocItemConstraint& constraint;
        RewriteResult failure;
    } state{context, *x, Err(RewriteError::unknown())};
    RustFormatShape source{shape.width, {shape.indent.block_indent, shape.indent.alignment}, shape.offset};
    Str out = STR_INIT;
    uint8_t status = rust_format_assoc_constraint(
        &out, type_text(rewrite_ident(context, x->ident)), x->gen_args != nullptr, x->is_equality, source,
        [](void* data, RustFormatShape next, bool args, Str* buffer) {
            auto& c = *static_cast<Context*>(data);
            const auto& node = c.constraint;
            Shape inner{next.width, Indent(next.indent.block, next.indent.alignment), next.offset};
            RewriteResult rewritten = [&]() -> RewriteResult {
                if (args) return rewrite_generic_args(node.gen_args, c.rewrite, inner, node.gen_args->span);
                if (node.is_equality)
                    return node.term_ty ? rewrite_result(c.rewrite, node.term_ty, inner)
                                        : rewrite_result(c.rewrite, &node.term_const, inner);
                static const rust::GenericBounds empty;
                return rewrite_result(c.rewrite, node.bounds ? node.bounds : &empty, inner);
            }();
            if (!rewritten) {
                c.failure = std::move(rewritten);
                return false;
            }
            str_append(buffer, type_text(*rewritten));
            return true;
        }, &state);
    std::string result(out.ptr ? out.ptr : "", out.len);
    str_free(&out);
    if (status == RUST_TYPE_PARAM_WIDTH) return Err(RewriteError::exceeds(shape.width, x->span));
    if (status == RUST_TYPE_PARAM_REWRITE) return std::move(state.failure);
    return result;
}

RewriteResult rewrite_result(const RewriteContext& context, const rust::WherePredicate* x, Shape shape) {
    TY_TRY(attrs_str, rewrite_attrs(context, x->attrs, shape));
    auto left = [&](StrView binder, std::string_view type, bool equality) {
        Str out = STR_INIT;
        rust_format_where_left(&out, binder, type_text(type), sv_from_cstr(type_bound_colon(context)), equality);
        std::string result(out.ptr ? out.ptr : "", out.len);
        str_free(&out);
        return result;
    };
    std::string pred_str;
    switch (x->kind) {
    case rust::WherePredicate::Bound: {
        TY_TRY(type_str, rewrite_result(context, x->bounded_ty, shape));
        Opt binder = rewrite_bound_params(context, shape, x->bound_generic_params);
        std::string lhs = left(binder ? type_text(*binder) : StrView{}, type_str, false);
        TY_TRY(r, rewrite_assign_rhs(context, std::move(lhs), RwNode::bounds(&x->bounds, bounds_span(x->bounds)),
                                     RhsAssignKind::bounds(), shape));
        pred_str = std::move(r);
        break;
    }
    case rust::WherePredicate::Region: {
        TY_TRY(r, rewrite_bounded_lifetime(x->lifetime, x->bounds, x->span, context, shape));
        pred_str = std::move(r);
        break;
    }
    case rust::WherePredicate::Eq: {
        TY_TRY(lhs, rewrite_result(context, x->lhs_ty, shape));
        std::string lhs_ty_str = left({}, lhs, true);
        TY_TRY(r, rewrite_assign_rhs(context, std::move(lhs_ty_str), RwNode::of(x->rhs_ty), RhsAssignKind::ty(),
                                     shape));
        pred_str = std::move(r);
        break;
    }
    }

    const rust::Attribute* last_attr = x->attrs.empty() ? nullptr : &x->attrs.back();
    if (last_attr) {
        Span gap = sp_new(last_attr->span.hi, x->span.lo);
        if (contains_comment(context.snippet(gap))) {
            Shape s = shape;
            s.width = std::min(shape.width, context.config->inline_attribute_width());
            return combine_strs_with_missing_comments(context, attrs_str, pred_str, gap, s, !last_attr->is_doc_comment);
        }
    }
    std::string indent = shape.indent.to_string_with_newline(*context.config);
    Str out = STR_INIT;
    rust_format_where_attach(&out, type_text(attrs_str), type_text(pred_str), type_text(indent),
                             x->attrs.size(), context.config->inline_attribute_width(),
                             last_attr && last_attr->is_doc_comment);
    std::string result(out.ptr ? out.ptr : "", out.len);
    str_free(&out);
    return result;
}

RewriteResult rewrite_result(const RewriteContext& ctx, const rust::GenericArg* x, Shape shape) {
    switch (x->kind) {
    case rust::GenericArg::Lifetime: return rewrite_result(ctx, &x->lifetime, shape);
    case rust::GenericArg::Type: return rewrite_result(ctx, x->ty, shape);
    case rust::GenericArg::Const: return rewrite_result(ctx, &x->konst, shape);
    }
    return Err(RewriteError::unknown());
}

RewriteResult rewrite_result(const RewriteContext& ctx, const rust::AnonConst* x, Shape shape) {
    return format_expr(x->value, ExprType::SubExpression, ctx, shape);
}

RewriteResult rewrite_result(const RewriteContext& ctx, const rust::Lifetime* x, Shape) {
    return std::string(ctx.snippet(x->ident.span));
}

RewriteResult rewrite_result(const RewriteContext& context, const rust::GenericBound* x, Shape shape) {
    switch (x->kind) {
    case rust::GenericBound::Trait: {
        std::string_view snippet = context.snippet(x->span());
        bool has_paren = starts_with(snippet, "(") && ends_with(snippet, ")");
        TY_TRY(s, rewrite_result(context, &x->trait, shape));
        if (has_paren) return "(" + s + ")";
        return s;
    }
    case rust::GenericBound::Use: {
        std::vector<OverflowableItem> args;
        args.reserve(x->use_args.size());
        for (const rust::PreciseCapturingArg& a : x->use_args) args.push_back(RwNode::of(&a));
        return rewrite_with_angle_brackets(context, "use", args, shape, x->use_span);
    }
    case rust::GenericBound::Outlives: return rewrite_result(context, &x->lifetime, shape);
    }
    return Err(RewriteError::unknown());
}

RewriteResult rewrite_result(const RewriteContext& context, const rust::GenericBounds* x, Shape shape) {
    if (x->empty()) return std::string();
    return join_bounds(context, shape, *x, true);
}

RewriteResult rewrite_result(const RewriteContext& context, const rust::GenericParam* x, Shape shape) {
    // FIXME: If there are more than one attributes, this will force multiline.
    RewriteResult attrs_rw = rewrite_attrs(context, x->attrs, shape);
    std::string result = attrs_rw ? *attrs_rw : std::string();
    bool constant = x->kind == rust::GenericParam::Const;
    RustFormatTypeParam input{type_text(rewrite_ident(context, x->ident)), sv_from_cstr(type_bound_colon(context)),
                              constant, !x->bounds.empty(), constant && x->const_default,
                              x->kind == rust::GenericParam::Type && x->default_ty};
    struct Context {
        const RewriteContext& rewrite;
        const rust::GenericParam& param;
        RewriteResult result;
    } state{context, *x, Err(RewriteError::unknown())};
    RustFormatShape source{shape.width, {shape.indent.block_indent, shape.indent.alignment}, shape.offset};
    Str out = STR_INIT;
    uint8_t status = rust_format_type_param(&out, input, source, [](void* data, uint8_t part, RustFormatShape next,
                                                                   Str* text) {
        auto& c = *static_cast<Context*>(data);
        Shape inner{next.width, Indent(next.indent.block, next.indent.alignment), next.offset};
        switch (part) {
        case RUST_TYPE_PARAM_CONST_TYPE: c.result = rewrite_result(c.rewrite, c.param.const_ty, inner); break;
        case RUST_TYPE_PARAM_CONST_DEFAULT:
            c.result = rewrite_result(c.rewrite, c.param.const_default, inner); break;
        case RUST_TYPE_PARAM_BOUNDS: c.result = rewrite_result(c.rewrite, &c.param.bounds, inner); break;
        case RUST_TYPE_PARAM_TYPE_DEFAULT:
            c.result = rewrite_result(c.rewrite, c.param.default_ty, inner); break;
        }
        if (!c.result) return false;
        str_append(text, type_text(*c.result));
        return true;
    }, &state);
    std::string param(out.ptr ? out.ptr : "", out.len);
    str_free(&out);
    if (status == RUST_TYPE_PARAM_WIDTH) return Err(RewriteError::exceeds(shape.width, spanned(x)));
    if (status == RUST_TYPE_PARAM_REWRITE) return std::move(state.result);

    const rust::Attribute* last_attr = x->attrs.empty() ? nullptr : &x->attrs.back();
    bool doc = last_attr && last_attr->is_doc_comment;
    if (last_attr) {
        uint32_t start = constant ? x->const_span.lo : x->ident.span.lo;
        Span gap = sp_new(last_attr->span.hi, start);
        if (contains_comment(context.snippet(gap)))
            return combine_strs_with_missing_comments(context, result, param, gap, shape, !doc);
    }
    std::string indent = doc ? shape.indent.to_string_with_newline(*context.config) : std::string();
    rust_format_type_param_attach(&out, type_text(result), type_text(param), type_text(indent), doc);
    result.assign(out.ptr ? out.ptr : "", out.len);
    str_free(&out);
    return result;
}

RewriteResult rewrite_result(const RewriteContext& context, const rust::PolyTraitRef* x, Shape shape0) {
    static_assert(static_cast<uint8_t>(rust::BoundConstnessKind::Never) == RUST_BOUND_CONST_NEVER);
    static_assert(static_cast<uint8_t>(rust::BoundConstnessKind::Always) == RUST_BOUND_CONST_ALWAYS);
    static_assert(static_cast<uint8_t>(rust::BoundConstnessKind::Maybe) == RUST_BOUND_CONST_MAYBE);
    static_assert(static_cast<uint8_t>(rust::BoundPolarityKind::Positive) == RUST_BOUND_POSITIVE);
    static_assert(static_cast<uint8_t>(rust::BoundPolarityKind::Negative) == RUST_BOUND_NEGATIVE);
    static_assert(static_cast<uint8_t>(rust::BoundPolarityKind::Maybe) == RUST_BOUND_MAYBE);
    Opt binder = rewrite_bound_params(context, shape0, x->bound_generic_params);
    RustFormatShape shape{shape0.width, {shape0.indent.block_indent, shape0.indent.alignment}, shape0.offset};
    Str out = STR_INIT;
    bool valid = rust_format_spell_trait_prefix(&out, &shape, binder ? type_text(*binder) : StrView{},
        static_cast<uint8_t>(x->modifiers.constness), x->modifiers.async_,
        static_cast<uint8_t>(x->modifiers.polarity));
    std::string prefix(out.ptr ? out.ptr : "", out.len);
    str_free(&out);
    if (!valid) return Err(RewriteError::exceeds(shape.width, x->span));
    Shape inner{shape.width, Indent(shape.indent.block, shape.indent.alignment), shape.offset};
    TY_TRY(path_str, rewrite_trait_ref(context, x->trait_ref, inner));
    return prefix + path_str;
}

RewriteResult rewrite_trait_ref(const RewriteContext& ctx, const rust::Path* trait_ref, Shape shape) {
    return rewrite_path(ctx, PathContext::Type, nullptr, trait_ref, shape);
}

RewriteResult rewrite_result(const RewriteContext& context, const rust::Ty* x, Shape shape) {
    DepthGuard g(*context.state);
    switch (x->kind) {
    case rust::TyKind::TraitObject: {
        // we have to consider 'dyn' keyword is used or not!!!
        Shape s = shape;
        const char* prefix = "";
        if (x->dyn_syntax) {
            TY_TRY_SHAPE(s2, shape, offset_left(4), spanned(x));
            s = s2;
            prefix = "dyn ";
        }
        TY_TRY(res, rewrite_result(context, &x->bounds, s));
        // We may have falsely removed a trailing `+` inside macro call.
        if (context.inside_macro() && x->bounds.size() == 1 && ends_with(context.snippet(x->span), "+") &&
            !ends_with(res, "+")) {
            res += '+';
        }
        return prefix + res;
    }
    case rust::TyKind::Ptr: {
        const char* prefix = rust_format_type_pointer_prefix(x->mutbl == rust::Mutability::Mut);
        return rewrite_unary_prefix(context, prefix, RwNode::of(x->inner), shape);
    }
    case rust::TyKind::Ref:
    case rust::TyKind::PinnedRef: {
        struct Context {
            const RewriteContext& rewrite;
            const rust::Ty* type;
            Shape shape;
            RewriteResult result;
        } state{context, x, shape, Err(RewriteError::unknown())};
        static constexpr RustFormatTypeRefOps ops{
            [](void* data, StrView token) {
                const auto& c = *static_cast<const Context*>(data);
                return c.rewrite.snippet_provider->span_after(spanned(c.type), {token.ptr, token.len});
            },
            [](void* data, uint32_t lo, uint32_t hi) {
                const auto& c = *static_cast<const Context*>(data);
                return contains_comment(c.rewrite.snippet(sp_new(lo, hi)));
            },
            [](void* data, bool lifetime, RustFormatShape next, StrView* out) {
                auto& c = *static_cast<Context*>(data);
                Shape inner{next.width, Indent(next.indent.block, next.indent.alignment), next.offset};
                c.result = lifetime ? rewrite_result(c.rewrite, &c.type->lifetime, inner)
                                    : rewrite_result(c.rewrite, c.type->inner, inner);
                if (!c.result) return false;
                *out = type_text(*c.result);
                return true;
            },
            [](void* data, Str* prefix, StrView right, uint32_t lo, uint32_t hi, bool trim_left) {
                auto& c = *static_cast<Context*>(data);
                std::string_view left(prefix->ptr ? prefix->ptr : "", prefix->len);
                if (trim_left) left = trim_end(left);
                RewriteResult result = combine_strs_with_missing_comments(
                    c.rewrite, left, {right.ptr, right.len}, sp_new(lo, hi), c.shape, true);
                if (!result) {
                    c.result = std::move(result);
                    return false;
                }
                str_clear(prefix);
                str_append(prefix, type_text(*result));
                return true;
            },
        };
        RustFormatTypeRef ref{x->lifetime.ident.span.lo, x->lifetime.ident.span.hi, x->inner->span.lo,
                              x->has_lifetime, x->kind == rust::TyKind::PinnedRef,
                              x->mutbl == rust::Mutability::Mut};
        RustFormatShape source{shape.width, {shape.indent.block_indent, shape.indent.alignment}, shape.offset};
        Str out = STR_INIT;
        uint8_t status = rust_format_type_ref(&out, ref, source, &ops, &state);
        std::string result(out.ptr ? out.ptr : "", out.len);
        str_free(&out);
        if (status == RUST_TYPE_PARAM_WIDTH) return Err(RewriteError::exceeds(shape.width, spanned(x)));
        if (status == RUST_TYPE_PARAM_REWRITE) return std::move(state.result);
        return result;
    }
    // FIXME: we drop any comments here, even though it's a silly place to put
    // comments.
    case rust::TyKind::Paren:
    case rust::TyKind::Slice: {
        struct Context {
            const RewriteContext& rewrite;
            const rust::Ty* inner;
            RewriteResult result;
        } state{context, x->inner, Err(RewriteError::unknown())};
        RustFormatShape source{shape.width, {shape.indent.block_indent, shape.indent.alignment}, shape.offset};
        Str out = STR_INIT;
        uint8_t status = rust_format_type_delimited(
            &out, source, x->kind == rust::TyKind::Slice, context.config->style_edition() <= StyleEdition::E2021,
            context.config->max_width(), context.config->tab_spaces(),
            [](void* data, RustFormatShape next, StrView* rendered) {
                auto& c = *static_cast<Context*>(data);
                Shape inner{next.width, Indent(next.indent.block, next.indent.alignment), next.offset};
                c.result = rewrite_result(c.rewrite, c.inner, inner);
                if (!c.result) return false;
                *rendered = type_text(*c.result);
                return true;
            }, &state);
        std::string result(out.ptr ? out.ptr : "", out.len);
        str_free(&out);
        if (status == RUST_TYPE_PARAM_WIDTH) return Err(RewriteError::exceeds(shape.width, spanned(x)));
        if (status == RUST_TYPE_PARAM_REWRITE) return std::move(state.result);
        return result;
    }
    case rust::TyKind::Tup: {
        std::vector<OverflowableItem> items;
        items.reserve(x->elems.size());
        for (const rust::Ty* t : x->elems) items.push_back(RwNode::of(t));
        return rewrite_tuple(context, items, x->span, shape, x->elems.size() == 1);
    }
    case rust::TyKind::Path: return rewrite_path(context, PathContext::Type, x->qself, x->path, shape);
    case rust::TyKind::Array:
        return rewrite_pair(RwNode::of(x->inner), RwNode::of(x->len.value), PairParts{"[", "; ", "]"}, context, shape,
                            SeparatorPlace::Back);
    case rust::TyKind::Infer:
        if (shape.width >= 1) return std::string("_");
        return Err(RewriteError::exceeds(shape.width, spanned(x)));
    case rust::TyKind::FnPtr: return rewrite_fn_ptr(x->fn_ptr, x->span, context, shape);
    case rust::TyKind::Never: return std::string("!");
    case rust::TyKind::MacCall: return rewrite_macro(x->mac, context, shape, MacroPosition::Expression, x->span);
    case rust::TyKind::ImplicitSelf: return std::string();
    case rust::TyKind::ImplTrait: {
        // Empty trait is not a parser error.
        if (x->bounds.empty()) return std::string("impl");
        RewriteResult rw = RewriteResult(RewriteError::unknown());
        if (context.config->style_edition() <= StyleEdition::E2021) {
            rw = rewrite_result(context, &x->bounds, shape);
        } else if (context.config->style_edition() == StyleEdition::E2024) {
            rw = join_bounds(context, shape, x->bounds, false);
        } else {
            size_t offset = 5;  // "impl ".len()
            TY_TRY_SHAPE(s, shape, offset_left(offset), spanned(x));
            rw = join_bounds(context, s, x->bounds, false);
        }
        if (!rw) return Err(rw.error());
        Str out = STR_INIT;
        rust_format_spell_impl_trait(&out, type_text(*rw));
        std::string result(out.ptr, out.len);
        str_free(&out);
        return result;
    }
    case rust::TyKind::CVarArgs: return std::string("...");
    case rust::TyKind::Dummy:
    case rust::TyKind::Err: return std::string(context.snippet(x->span));
    // TyKind::Typeof is gone from rustc 1.97's AST (rustc rejects `typeof`); kept verbatim like Err.
    case rust::TyKind::Typeof: return std::string(context.snippet(x->span));
    case rust::TyKind::Pat: {
        TY_TRY(ty, rewrite_result(context, x->inner, shape));
        TY_TRY(pat, rewrite_result(context, x->pat, shape));
        return ty + " is " + pat;
    }
    case rust::TyKind::FieldOf: {
        TY_TRY(ty, rewrite_result(context, x->inner, shape));
        Str out = STR_INIT;
        rust_format_spell_field_type(&out, type_text(ty), x->has_variant ? type_text(x->variant.name) : StrView{},
                                    x->has_variant && x->variant.raw, type_text(x->field.name), x->field.raw);
        std::string result(out.ptr, out.len);
        str_free(&out);
        return result;
    }
    case rust::TyKind::UnsafeBinder: {
        Opt lifetimes = x->generic_params.empty() ? Opt(std::string()) :
            rewrite_bound_params(context, shape, x->generic_params);
        Str out = STR_INIT;
        if (lifetimes) rust_format_spell_type_binder(&out, true, type_text(*lifetimes));
        std::string result(out.ptr ? out.ptr : "", out.len);
        str_free(&out);

        // use_block_indent(): offset_left.
        TY_TRY_SHAPE(inner_ty_shape, shape, offset_left(result.size()), spanned(x));

        TY_TRY(rewrite, rewrite_result(context, x->inner, inner_ty_shape));
        result += rewrite;
        return result;
    }
    }
    return Err(RewriteError::unknown());
}

RewriteResult rewrite_result(const RewriteContext& context, const rust::TyPat* x, Shape shape) {
    switch (x->kind) {
    case rust::TyPat::Range:
        return rewrite_range_pat(context, shape, x->start ? x->start->value : nullptr,
                                 x->end ? x->end->value : nullptr, x->range_end, x->range_end_span, x->span);
    case rust::TyPat::Or: {
        bool first = true;
        std::string s;
        for (const rust::TyPat* variant : x->alts) {
            if (first) {
                first = false;
            } else {
                s += " | ";
            }
            TY_TRY(v, rewrite_result(context, variant, shape));
            s += v;
        }
        return s;
    }
    case rust::TyPat::NotNull:
    case rust::TyPat::Err: return Err(RewriteError::unknown());
    }
    return Err(RewriteError::unknown());
}

const rust::GenericBounds* opaque_ty(const rust::Ty* ty) {
    if (ty && ty->kind == rust::TyKind::ImplTrait) return &ty->bounds;
    return nullptr;
}

bool can_be_overflowed_type(const RewriteContext& context, const rust::Ty* ty, size_t len) {
    switch (ty->kind) {
    case rust::TyKind::Tup: return context.use_block_indent() && len == 1;
    case rust::TyKind::Ref:
    case rust::TyKind::PinnedRef:
    case rust::TyKind::Ptr: return can_be_overflowed_type(context, ty->inner, len);
    default: return false;
    }
}

/// Returns `None` if there is no `GenericParam` in the list
Opt rewrite_bound_params(const RewriteContext& context, Shape shape, const std::vector<rust::GenericParam*>& params) {
    std::vector<std::string> strs;
    strs.reserve(params.size());
    for (const rust::GenericParam* param : params) {
        Opt r = rewrite_result(context, param, shape).opt();
        if (!r) return std::nullopt;
        strs.push_back(std::move(*r));
    }
    std::string result = join(strs, ", ");
    if (result.empty()) return std::nullopt;
    return result;
}

}  // namespace rustfmt
