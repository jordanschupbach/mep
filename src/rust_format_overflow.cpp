// rust_format_overflow.cpp -- rustfmt's overflow.rs (and the RwNode dispatch)
// Ported from rustfmt (rust-lang/rust 1.97.1 src/tools/rustfmt, MIT OR Apache-2.0).
// See rust_format_internal.h for the conventions.
#include "rust_format_internal.h"
#include "rust_format_overflow_core.h"

#include <algorithm>

namespace rustfmt {

// ===========================================================================
// RwNode: the `R: Rewrite + Spanned` dispatch.

RewriteResult rewrite_result(const RewriteContext& ctx, const RwNode& n, Shape shape) {
    switch (n.kind) {
    case RwNode::None: panic("rewrite_result: empty RwNode");
    case RwNode::Expr: return rewrite_result(ctx, n.as<rust::Expr>(), shape);
    case RwNode::GenericParam: return rewrite_result(ctx, n.as<rust::GenericParam>(), shape);
    case RwNode::MacroArg: return rewrite_result(ctx, n.as<MacroArg>(), shape);
    case RwNode::MetaItemInner: return rewrite_result(ctx, n.as<MetaItemInner>(), shape);
    case RwNode::SegmentParam: return rewrite_result(ctx, n.as<SegmentParam>(), shape);
    case RwNode::FieldDef: return rewrite_result(ctx, n.as<rust::FieldDef>(), shape);
    case RwNode::TuplePatField: return rewrite_result(ctx, n.as<TuplePatField>(), shape);
    case RwNode::Ty: return rewrite_result(ctx, n.as<rust::Ty>(), shape);
    case RwNode::Pat: return rewrite_result(ctx, n.as<rust::Pat>(), shape);
    case RwNode::PreciseCapturingArg: return rewrite_result(ctx, n.as<rust::PreciseCapturingArg>(), shape);
    case RwNode::GenericBounds: return rewrite_result(ctx, n.as<rust::GenericBounds>(), shape);
    case RwNode::GenericBound: return rewrite_result(ctx, n.as<rust::GenericBound>(), shape);
    case RwNode::Lifetime: return rewrite_result(ctx, n.as<rust::Lifetime>(), shape);
    case RwNode::AnonConst: return rewrite_result(ctx, n.as<rust::AnonConst>(), shape);
    case RwNode::Path: panic("rewrite_result: rustfmt has no Rewrite for ast::Path (use TraitRef)");
    case RwNode::UseTree: panic("rewrite_result: UseTree is rewritten by imports.rs, not through RwNode");
    case RwNode::RangeOperand: return rewrite_result(ctx, n.as<RangeOperand>(), shape);
    case RwNode::FnRetTy: return rewrite_result(ctx, n.as<rust::FnRetTy>(), shape);
    case RwNode::TyPat: return rewrite_result(ctx, n.as<rust::TyPat>(), shape);
    case RwNode::TraitRef: return rewrite_trait_ref(ctx, n.as<rust::Path>(), shape);
    case RwNode::PolyTraitRef: return rewrite_result(ctx, n.as<rust::PolyTraitRef>(), shape);
    case RwNode::Opaque:
        if (!n.opaque_rewrite) panic("rewrite_result: Opaque RwNode without a rewrite");
        return n.opaque_rewrite(ctx, shape);
    }
    panic("rewrite_result: bad RwNode kind");
}

Span spanned(const RwNode& n) {
    switch (n.kind) {
    case RwNode::None: panic("spanned: empty RwNode");
    case RwNode::Expr: return spanned(n.as<rust::Expr>());
    case RwNode::GenericParam: return spanned(n.as<rust::GenericParam>());
    case RwNode::MacroArg: return spanned(n.as<MacroArg>());
    case RwNode::MetaItemInner: return spanned(n.as<MetaItemInner>());
    case RwNode::SegmentParam: return spanned(n.as<SegmentParam>());
    case RwNode::FieldDef: return spanned(n.as<rust::FieldDef>());
    case RwNode::TuplePatField: return spanned(n.as<TuplePatField>());
    case RwNode::Ty: return spanned(n.as<rust::Ty>());
    case RwNode::Pat: return spanned(n.as<rust::Pat>());
    case RwNode::PreciseCapturingArg: return spanned(n.as<rust::PreciseCapturingArg>());
    case RwNode::GenericBound: return spanned(n.as<rust::GenericBound>());
    case RwNode::Lifetime: return n.as<rust::Lifetime>()->ident.span;
    case RwNode::AnonConst: return spanned(n.as<rust::AnonConst>()->value);
    case RwNode::Path: return n.as<rust::Path>()->span;
    case RwNode::UseTree: return n.as<rust::UseTree>()->span;
    case RwNode::RangeOperand: return spanned(n.as<RangeOperand>());
    case RwNode::FnRetTy: return spanned(n.as<rust::FnRetTy>());
    case RwNode::TyPat: return n.as<rust::TyPat>()->span;
    case RwNode::TraitRef: return n.as<rust::Path>()->span;
    case RwNode::PolyTraitRef: return n.as<rust::PolyTraitRef>()->span;
    case RwNode::GenericBounds:
    case RwNode::Opaque: return n.span_override;
    }
    panic("spanned: bad RwNode kind");
}

// ===========================================================================
// overflow.rs

namespace {

// OverflowableItem::has_attrs
bool overflowable_has_attrs(const OverflowableItem& it) {
    switch (it.kind) {
    case RwNode::Expr: return !it.as<rust::Expr>()->attrs.empty();
    case RwNode::GenericParam: return !it.as<rust::GenericParam>()->attrs.empty();
    case RwNode::FieldDef: return !it.as<rust::FieldDef>()->attrs.empty();
    case RwNode::MacroArg: {
        const MacroArg* m = it.as<MacroArg>();
        if (m->kind == MacroArg::Expr) return !m->expr->attrs.empty();
        if (m->kind == MacroArg::Item) return !m->item->attrs.empty();
        return false;
    }
    default: return false;
    }
}

// OverflowableItem::special_cases: base cases chained with the additional ones.
std::optional<size_t> find_special_case(const OverflowableItem& it, const Config& config, std::string_view callee) {
    size_t before;
    if (!rust_format_overflow_special(sv_make(callee.data(), callee.size()), it.kind == RwNode::MacroArg,
                                     it.kind == RwNode::MetaItemInner,
                                     config.style_edition() >= StyleEdition::E2024, &before)) {
        return std::nullopt;
    }
    return before;
}

std::vector<OverflowableItem> sub_items(const std::vector<OverflowableItem>& v, size_t b, size_t e) {
    return std::vector<OverflowableItem>(v.begin() + static_cast<std::ptrdiff_t>(b),
                                         v.begin() + static_cast<std::ptrdiff_t>(e));
}

}  // namespace

bool overflowable_is_simple(const OverflowableItem& it) {
    switch (it.kind) {
    case RwNode::Expr: return is_simple_expr(it.as<rust::Expr>());
    case RwNode::MacroArg: {
        const MacroArg* m = it.as<MacroArg>();
        if (m->kind == MacroArg::Keyword) return true;
        if (m->kind == MacroArg::Expr) return is_simple_expr(m->expr);
        return false;
    }
    case RwNode::MetaItemInner: {
        const MetaItemInner* mi = it.as<MetaItemInner>();
        if (mi->is_lit) return true;
        return mi->mi->kind == MetaItem::Word;
    }
    // FIXME: Why don't we consider `SegmentParam` to be simple?
    // FIXME: If we also fix `SegmentParam`, then we should apply the same
    // heuristic to `PreciseCapturingArg`.
    default: return false;
    }
}

bool overflowable_is_expr(const OverflowableItem& it) {
    return it.kind == RwNode::Expr || (it.kind == RwNode::MacroArg && it.as<MacroArg>()->kind == MacroArg::Expr);
}

bool overflowable_is_nested_call(const OverflowableItem& it) {
    if (it.kind == RwNode::Expr) return is_nested_call(it.as<rust::Expr>());
    if (it.kind == RwNode::MacroArg && it.as<MacroArg>()->kind == MacroArg::Expr) {
        return is_nested_call(it.as<MacroArg>()->expr);
    }
    return false;
}

const rust::Expr* overflowable_to_expr(const OverflowableItem& it) {
    if (it.kind == RwNode::Expr) return it.as<rust::Expr>();
    if (it.kind == RwNode::MacroArg && it.as<MacroArg>()->kind == MacroArg::Expr) return it.as<MacroArg>()->expr;
    return nullptr;
}

bool overflowable_can_be_overflowed(const OverflowableItem& it, const RewriteContext& ctx, size_t len) {
    switch (it.kind) {
    case RwNode::Expr: return can_be_overflowed_expr(ctx, it.as<rust::Expr>(), len);
    case RwNode::MacroArg: {
        const MacroArg* m = it.as<MacroArg>();
        switch (m->kind) {
        case MacroArg::Expr: return can_be_overflowed_expr(ctx, m->expr, len);
        case MacroArg::Ty: return can_be_overflowed_type(ctx, m->ty, len);
        case MacroArg::Pat: return false;
        case MacroArg::Item: return len == 1;
        case MacroArg::Keyword: return false;
        }
        return false;
    }
    case RwNode::MetaItemInner:
        if (len == 1) return !it.as<MetaItemInner>()->is_lit;
        return false;
    case RwNode::SegmentParam: {
        const SegmentParam* sp = it.as<SegmentParam>();
        if (sp->kind == SegmentParam::Type) return can_be_overflowed_type(ctx, sp->ty, len);
        return false;
    }
    case RwNode::TuplePatField: return can_be_overflowed_pat(ctx, it.as<TuplePatField>(), len);
    case RwNode::Ty: return can_be_overflowed_type(ctx, it.as<rust::Ty>(), len);
    default: return false;
    }
}

namespace {

bool can_be_overflowed(const RewriteContext& ctx, const std::vector<OverflowableItem>& items) {
    if (items.empty()) return false;
    return overflowable_can_be_overflowed(items.back(), ctx, items.size());
}

StrView overflow_text(std::string_view text) { return sv_make(text.data(), text.size()); }

StrView overflow_item_text(const void* opaque, size_t index) {
    const auto& items = *static_cast<const std::vector<ListItem>*>(opaque);
    return overflow_text(items[index].inner_as_ref());
}

std::optional<Shape> last_item_shape(const std::vector<OverflowableItem>& lists, const std::vector<ListItem>& items,
                                     Shape shape, size_t args_max_width) {
    if (items.size() == 1 && lists.empty()) return std::nullopt;
    bool single_nested = items.size() == 1 && overflowable_is_nested_call(lists[0]);
    RustFormatShape attempt{shape.width, {shape.indent.block_indent, shape.indent.alignment}, shape.offset};
    if (!rust_format_overflow_last_shape(&attempt, items.size(), single_nested, args_max_width,
                                         overflow_item_text, &items))
        return std::nullopt;
    return Shape{attempt.width, shape.indent, attempt.offset};
}

struct Context {
    const RewriteContext& context;
    const std::vector<OverflowableItem>& items;
    std::string_view ident;
    std::string_view prefix;
    std::string_view suffix;
    Shape one_line_shape;
    Shape nested_shape;
    Span span;
    size_t item_max_width = 0;
    size_t one_line_width = 0;
    std::optional<SeparatorTactic> force_separator_tactic;
    std::optional<std::pair<std::string_view, std::string_view>> custom_delims;

    Context(const RewriteContext& ctx, const std::vector<OverflowableItem>& items_, std::string_view ident_,
            Shape shape, Span span_, std::string_view prefix_, std::string_view suffix_, size_t item_max_width_,
            std::optional<SeparatorTactic> force_separator_tactic_,
            std::optional<std::pair<std::string_view, std::string_view>> custom_delims_)
        : context(ctx), items(items_), ident(ident_), prefix(prefix_), suffix(suffix_), span(span_),
          item_max_width(item_max_width_), force_separator_tactic(force_separator_tactic_),
          custom_delims(custom_delims_) {
        RustFormatShape source{shape.width, {shape.indent.block_indent, shape.indent.alignment}, shape.offset};
        RustFormatOverflowShapes computed = rust_format_overflow_shapes(
            source, sv_make(ident.data(), ident.size()), ctx.config->tab_spaces(), ctx.config->max_width());
        auto project = [](RustFormatShape s) { return Shape{s.width, Indent(s.indent.block, s.indent.alignment), s.offset}; };
        one_line_width = computed.width;
        one_line_shape = project(computed.single);
        nested_shape = project(computed.nested);
    }

    const OverflowableItem* last_item() const { return items.empty() ? nullptr : &items.back(); }

    Span items_span() const {
        uint32_t span_lo = context.snippet_provider->span_after(span, prefix);
        return mk_sp(span_lo, span.hi);
    }

    Opt rewrite_last_item_with_overflow(ListItem& last_list_item, Shape shape) const {
        const OverflowableItem* last = last_item();
        if (!last) return std::nullopt;
        Opt rewrite;
        if (last->kind == RwNode::Expr) {
            const rust::Expr* expr = last->as<rust::Expr>();
            switch (expr->kind) {
            // When overflowing the closure which consists of a single control flow
            // expression, force to use block if its condition uses multi line.
            case rust::ExprKind::Closure:
                // If the argument consists of multiple closures, we do not overflow
                // the last closure.
                if (args_have_many_closure(items)) {
                    rewrite = std::nullopt;
                } else {
                    rewrite = rewrite_last_closure(context, expr, shape).opt();
                }
                break;

            // When overflowing the expressions which consists of a control flow
            // expression, avoid condition to use multi line.
            case rust::ExprKind::If:
            case rust::ExprKind::ForLoop:
            case rust::ExprKind::Loop:
            case rust::ExprKind::While:
            case rust::ExprKind::Match: {
                Opt cond = rewrite_cond(context, expr, shape);
                bool multi_line = cond.has_value() && contains(*cond, '\n');
                if (multi_line) {
                    rewrite = std::nullopt;
                } else {
                    rewrite = rustfmt::rewrite(context, *last, shape);
                }
                break;
            }

            default: rewrite = rustfmt::rewrite(context, *last, shape); break;
            }
        } else {
            rewrite = rustfmt::rewrite(context, *last, shape);
        }

        if (rewrite) {
            // splitn(2, *).next().unwrap() is always safe.
            size_t nl = rewrite->find('\n');
            last_list_item.item = RewriteResult(rewrite->substr(0, nl));
            return rewrite;
        }
        return std::nullopt;
    }

    DefinitiveListTactic default_tactic(const std::vector<ListItem>& list_items) const {
        struct TacticContext {
            const Context& call;
            const std::vector<ListItem>& list;
        } state{*this, list_items};
        static constexpr RustFormatOverflowTacticOps ops{
            [](const void* opaque, size_t index) {
                const auto& c = *static_cast<const TacticContext*>(opaque);
                const auto& arg = c.list[index];
                return RustFormatListMeasure{overflow_text(arg.inner_as_ref()),
                    arg.pre_comment ? overflow_text(*arg.pre_comment) : StrView{},
                    arg.post_comment ? overflow_text(*arg.post_comment) : StrView{}};
            },
            [](const void* opaque, size_t* before, bool* simple) {
                const auto& c = static_cast<const TacticContext*>(opaque)->call;
                auto result = maybe_get_args_offset(c.ident, c.items, *c.context.config);
                if (!result) return false;
                *simple = result->first;
                *before = result->second;
                return true;
            },
            [](const void* opaque) {
                return is_every_expr_simple(static_cast<const TacticContext*>(opaque)->call.items);
            },
        };
        size_t special = 0;
        uint8_t kind = rust_format_overflow_tactic(list_items.size(), item_max_width, one_line_width,
            nested_shape.width, context.config->short_array_element_width_threshold(), &ops, &state, &special);
        return {static_cast<DefinitiveListTacticKind>(kind), special};
    }

    DefinitiveListTactic try_overflow_last_item(std::vector<ListItem>& list_items) const {
        // 1 = "("
        bool combine_arg_with_callee = items.size() == 1 && overflowable_is_expr(items[0]) &&
                                       !overflowable_has_attrs(items[0]) &&
                                       ident.size() < context.config->tab_spaces();
        bool overflow_last = combine_arg_with_callee || can_be_overflowed(context, items);

        // Replace the last item with its first line to see if it fits with
        // first arguments.
        Opt placeholder;
        if (overflow_last) {
            struct RestoreChain {
                const RewriteContext& context;
                bool original;
                ~RestoreChain() { context.force_one_line_chain = original; }
            } restore{context, context.force_one_line_chain};
            const OverflowableItem* last = last_item();
            if (last && last->kind == RwNode::Expr && !combine_arg_with_callee &&
                is_method_call(last->as<rust::Expr>())) {
                context.force_one_line_chain = true;
            } else if (last && last->kind == RwNode::MacroArg && last->as<MacroArg>()->kind == MacroArg::Expr &&
                       !combine_arg_with_callee && is_method_call(last->as<MacroArg>()->expr) &&
                       context.config->style_edition() >= StyleEdition::E2024) {
                context.force_one_line_chain = true;
            }
            std::optional<Shape> arg_shape = last_item_shape(items, list_items, one_line_shape, item_max_width);
            Opt result;
            if (arg_shape) result = rewrite_last_item_with_overflow(list_items[items.size() - 1], *arg_shape);
            placeholder = std::move(result);
        }

        DefinitiveListTactic tactic = definitive_tactic(
            list_items, ListTactic::LimitedHorizontalVertical(item_max_width), Separator::Comma, one_line_width);

        uint8_t action = rust_format_overflow_last_action(
            items.size(), tactic == DefinitiveListTactic::Horizontal(),
            placeholder ? overflow_text(*placeholder) : StrView{});
        if (action == RUST_OVERFLOW_TRY_UNBROKEN) {
            Opt candidate = rustfmt::rewrite(context, items.back(), nested_shape);
            if (candidate && !contains(*candidate, '\n')) {
                list_items.back().item = unknown_error(std::move(candidate));
            } else {
                list_items.back().item = RewriteResult(std::move(*placeholder));
            }
        } else if (action == RUST_OVERFLOW_KEEP_LAST) {
            list_items.back().item = unknown_error(std::move(placeholder));
        } else if (!items.empty()) {
            list_items[items.size() - 1].item = unknown_error(rustfmt::rewrite(context, items.back(), nested_shape));

            tactic = default_tactic(list_items);
        }

        return tactic;
    }

    Expected<std::pair<bool, std::string>> rewrite_items() const {
        Span items_sp = items_span();

        std::vector<ListItem> list_items = itemize_list(
            *context.snippet_provider, items.size(), suffix, ",",
            [&](size_t k) { return spanned(items[k]).lo; }, [&](size_t k) { return spanned(items[k]).hi; },
            [&](size_t k) { return rewrite_result(context, items[k], nested_shape); }, items_sp.lo, items_sp.hi,
            true);

        // Try letting the last argument overflow to the next line with block
        // indentation. If its first line fits on one line with the other arguments,
        // we format the function arguments horizontally.
        DefinitiveListTactic tactic = try_overflow_last_item(list_items);
        SeparatorTactic trailing_separator = SeparatorTactic::Vertical;  // config.trailing_comma()
        if (force_separator_tactic) trailing_separator = *force_separator_tactic;
        // (!use_block_indent() => Never: never with the default indent_style)
        bool ends_with_newline =
            rust_format_overflow_ends_with_newline(static_cast<uint8_t>(tactic.kind), context.use_block_indent());

        ListFormatting fmt(nested_shape, *context.config);
        fmt.tactic(tactic).trailing_separator(trailing_separator).ends_with_newline(ends_with_newline);

        RewriteResult r = write_list(list_items, fmt);
        if (!r) return Expected<std::pair<bool, std::string>>(r.error());
        return std::make_pair(tactic == DefinitiveListTactic::Horizontal(), std::move(*r));
    }

    std::string wrap_items(std::string_view items_str, Shape shape_in, bool is_extendable) const {
        auto view = [](std::string_view s) { return sv_make(s.data(), s.size()); };
        std::string_view pfx = custom_delims ? custom_delims->first : prefix;
        std::string_view sfx = custom_delims ? custom_delims->second : suffix;
        std::string inner = nested_shape.indent.to_string_with_newline(*context.config);
        std::string outer = shape_in.block().indent.to_string_with_newline(*context.config);
        Str out = STR_INIT;
        rust_format_spell_overflow_call(&out, {view(ident), view(pfx), view(sfx), view(items_str), view(inner),
            view(outer), shape_in.width, context.use_block_indent(),
            context.config->style_edition() >= StyleEdition::E2024, context.inside_macro(), is_extendable});
        std::string result(out.ptr ? out.ptr : "", out.len);
        str_free(&out);
        return result;
    }

    RewriteResult rewrite(Shape shape) const {
        Expected<std::pair<bool, std::string>> r = rewrite_items();
        if (!r) return Err(r.error());
        auto& [extendable, items_str] = *r;

        // If we are using visual indent style and failed to format, retry with block indent.
        // (non-default config: indent_style = Visual -- need_block_indent / use_block retry)

        return RewriteResult(wrap_items(items_str, shape, extendable));
    }
};

}  // namespace

RewriteResult rewrite_with_parens(const RewriteContext& ctx, std::string_view ident,
                                  const std::vector<OverflowableItem>& items, Shape shape, Span span,
                                  size_t item_max_width, std::optional<SeparatorTactic> force_separator_tactic) {
    return Context(ctx, items, ident, shape, span, "(", ")", item_max_width, force_separator_tactic, std::nullopt)
        .rewrite(shape);
}

RewriteResult rewrite_with_angle_brackets(const RewriteContext& ctx, std::string_view ident,
                                          const std::vector<OverflowableItem>& items, Shape shape, Span span) {
    return Context(ctx, items, ident, shape, span, "<", ">", ctx.config->max_width(), std::nullopt, std::nullopt)
        .rewrite(shape);
}

RewriteResult rewrite_with_square_brackets(const RewriteContext& ctx, std::string_view name,
                                           const std::vector<OverflowableItem>& items, Shape shape, Span span,
                                           std::optional<SeparatorTactic> force_separator_tactic,
                                           std::optional<Delimiter> delim_token) {
    std::string_view lhs = "[", rhs = "]";
    if (delim_token == Delimiter::Parenthesis) {
        lhs = "(";
        rhs = ")";
    } else if (delim_token == Delimiter::Brace) {
        lhs = "{";
        rhs = "}";
    }
    return Context(ctx, items, name, shape, span, lhs, rhs, ctx.config->array_width(), force_separator_tactic,
                   std::make_pair(std::string_view("["), std::string_view("]")))
        .rewrite(shape);
}

/// In case special-case style is required, returns an offset from which we start horizontal layout.
std::optional<std::pair<bool, size_t>> maybe_get_args_offset(std::string_view callee_str,
                                                             const std::vector<OverflowableItem>& args,
                                                             const Config& config) {
    if (args.empty()) return std::nullopt;
    if (std::optional<size_t> found = find_special_case(args[0], config, callee_str)) {
        size_t num_args_before = *found;
        bool all_simple = args.size() > num_args_before &&
                          is_every_expr_simple(sub_items(args, 0, num_args_before)) &&
                          is_every_expr_simple(sub_items(args, num_args_before + 1, args.size()));
        return std::make_pair(all_simple, num_args_before);
    }
    return std::nullopt;
}

}  // namespace rustfmt
