// rust_format_pairs.cpp -- rustfmt's pairs.rs
// Ported from rustfmt (rust-lang/rust 1.97.1 src/tools/rustfmt, MIT OR Apache-2.0).
// See rust_format_internal.h for the conventions.
#include "rust_format_internal.h"
#include "rust_format_pairs.h"

#include <algorithm>
#include <cstdlib>

namespace rustfmt {

namespace {

// PairList<'_, '_, ast::Expr>: the flattened binop chain.
struct PairList {
    std::vector<std::pair<const rust::Expr*, RewriteResult>> list;
    std::string_view separator;
    Span span;
};

bool is_ident_or_bool_lit(const rust::Expr* expr) {
    switch (expr->kind) {
    case rust::ExprKind::Path: return expr->qself == nullptr && expr->path->segments.size() == 1;
    case rust::ExprKind::Lit: return expr->lit.kind == rust::LitKind::Bool;
    case rust::ExprKind::Unary:
    case rust::ExprKind::AddrOf:
    case rust::ExprKind::Paren:
    case rust::ExprKind::Try: return is_ident_or_bool_lit(expr->lhs);
    default: return false;
    }
}

size_t let_chain_count(const PairList& pl) {
    size_t n = 0;
    for (const auto& e : pl.list) {
        if (e.first->kind == rust::ExprKind::Let) n++;
    }
    return n;
}

bool can_rewrite_let_chain_single_line(const PairList& pl) {
    if (pl.list.size() != 2) return false;

    bool fist_item_is_ident_or_bool_lit = is_ident_or_bool_lit(pl.list[0].first);
    bool second_item_is_let_chain = pl.list[1].first->kind == rust::ExprKind::Let;

    return fist_item_is_ident_or_bool_lit && second_item_is_let_chain;
}

// impl FlattenPair for ast::Expr: flatten
std::optional<PairList> flatten(const rust::Expr* self, const RewriteContext& ctx, Shape shape) {
    if (self->kind != rust::ExprKind::Binary) return std::nullopt;
    rust::BinOpKind top_op = self->binop;

    auto default_rewrite = [&](const rust::Expr* node, size_t sep, bool is_first) -> RewriteResult {
        if (is_first) return rewrite_result(ctx, node, shape);
        size_t nested_overhead = sep + 1;
        size_t rhs_offset = shape.rhs_overhead(*ctx.config);
        // non-default config: indent_style = Visual
        Shape ns0 = shape.block_indent(ctx.config->tab_spaces()).with_max_width(*ctx.config);
        std::optional<Shape> nested_shape = ns0.sub_width(rhs_offset);
        if (!nested_shape) return Err(RewriteError::exceeds(ns0.exceeds(node->span)));
        // binop_separator = Front (default)
        std::optional<Shape> default_shape = nested_shape->offset_left(nested_overhead);
        if (!default_shape) return Err(RewriteError::exceeds(nested_shape->exceeds(node->span)));
        return rewrite_result(ctx, node, *default_shape);
    };

    struct Operands {
        RustFormatOperands list;
        ~Operands() { std::free(list.items); }
    } operands{rust_format_flatten_pairs(self, static_cast<uint8_t>(top_op), [](const void* opaque) {
        const auto* expr = static_cast<const rust::Expr*>(opaque);
        return RustFormatBinaryNode{expr->lhs, expr->rhs, static_cast<uint8_t>(expr->binop),
                                    expr->kind == rust::ExprKind::Binary};
    })};
    PairList pl;
    pl.span = spanned(self);
    pl.list.reserve(operands.list.len);
    pl.separator = rust::binop_str(top_op);
    for (size_t i = 0; i < operands.list.len; ++i) {
        const auto* node = static_cast<const rust::Expr*>(operands.list.items[i]);
        pl.list.emplace_back(node, default_rewrite(node, pl.separator.size(), i == 0));
    }

    return pl;
}

}  // namespace

RewriteResult rewrite_all_pairs(const rust::Expr* expr, Shape shape, const RewriteContext& ctx) {
    std::optional<PairList> list = flatten(expr, ctx, shape);
    if (!list) return Err(RewriteError::unknown());
    struct Context {
        const PairList& list;
        Shape shape;
        const RewriteContext& ctx;
        RewriteResult operand;
        std::string output;
    } context{*list, shape, ctx, RewriteResult(RewriteError::unknown()), {}};
    static const RustFormatChainOps ops{
        [](void* opaque, size_t i, StrView* output) {
            auto& c = *static_cast<Context*>(opaque);
            const RewriteResult& def = c.list.list[i].second;
            if (!def) {
                c.operand = Err(def.error());
                return false;
            }
            *output = sv_make(def->data(), def->size());
            return true;
        },
        [](void* opaque, size_t i, RustFormatShape layout, StrView* output) {
            auto& c = *static_cast<Context*>(opaque);
            Shape shape{layout.width, Indent(layout.indent.block, layout.indent.alignment), layout.offset};
            c.operand = rewrite_result(c.ctx, c.list.list[i].first, shape);
            if (!c.operand) return false;
            *output = sv_make(c.operand->data(), c.operand->size());
            return true;
        },
        [](void* opaque, StrView text) {
            if (text.len) static_cast<Context*>(opaque)->output.append(text.ptr, text.len);
        },
        [](void* opaque) {
            const auto& text = static_cast<Context*>(opaque)->output;
            return sv_make(text.data(), text.size());
        },
        [](void* opaque) { static_cast<Context*>(opaque)->output.clear(); },
        [](void* opaque, RustFormatIndent indent) {
            auto& c = *static_cast<Context*>(opaque);
            c.output += Indent(indent.block, indent.alignment).to_string_with_newline(*c.ctx.config);
        },
        [](void* opaque, size_t width) {
            auto& c = *static_cast<Context*>(opaque);
            c.operand = Err(RewriteError::exceeds(width, c.list.span));
        },
        [](void* opaque) {
            const auto& c = *static_cast<Context*>(opaque);
            return filtered_str_fits(c.output, c.ctx.config->max_width(), c.shape);
        },
    };
    bool horizontal = let_chain_count(*list) == 0 || can_rewrite_let_chain_single_line(*list);
    RustFormatShape layout{shape.width, {shape.indent.block_indent, shape.indent.alignment}, shape.offset};
    if (!rust_format_rewrite_chain(list->list.size(), sv_make(list->separator.data(), list->separator.size()), layout,
                                   ctx.config->max_width(), ctx.config->tab_spaces(), horizontal, &ops, &context))
        return std::move(context.operand);
    return RewriteResult(std::move(context.output));
}

// Rewrites a single pair.
RewriteResult rewrite_pair(const RwNode& lhs, const RwNode& rhs, PairParts pp, const RewriteContext& ctx,
                           Shape shape, SeparatorPlace separator_place) {
    struct Context {
        const RwNode& lhs;
        const RwNode& rhs;
        const RewriteContext& ctx;
        RewriteResult operand;
        std::string output;
    } context{lhs, rhs, ctx, RewriteResult(RewriteError::unknown()), {}};
    static const RustFormatPairOps ops{
        [](void* opaque, bool rhs, RustFormatShape layout, StrView* output) {
            auto& c = *static_cast<Context*>(opaque);
            Shape shape{layout.width, Indent(layout.indent.block, layout.indent.alignment), layout.offset};
            c.operand = rewrite_result(c.ctx, rhs ? c.rhs : c.lhs, shape);
            if (!c.operand) return false;
            *output = sv_make(c.operand->data(), c.operand->size());
            return true;
        },
        [](void* opaque, StrView text) {
            if (text.len) static_cast<Context*>(opaque)->output.append(text.ptr, text.len);
        },
        [](void* opaque) {
            const auto& text = static_cast<Context*>(opaque)->output;
            return sv_make(text.data(), text.size());
        },
        [](void* opaque, RustFormatIndent indent) {
            auto& c = *static_cast<Context*>(opaque);
            c.output += Indent(indent.block, indent.alignment).to_string_with_newline(*c.ctx.config);
        },
        [](void* opaque, size_t width) {
            auto& c = *static_cast<Context*>(opaque);
            c.operand = Err(RewriteError::exceeds(width, spanned(c.rhs)));
        },
    };
    RustFormatShape layout{shape.width, {shape.indent.block_indent, shape.indent.alignment}, shape.offset};
    if (!rust_format_rewrite_pair(sv_make(pp.prefix.data(), pp.prefix.size()), sv_make(pp.infix.data(), pp.infix.size()),
                                  sv_make(pp.suffix.data(), pp.suffix.size()), layout,
                                  separator_place == SeparatorPlace::Back, ctx.config->max_width(),
                                  ctx.config->tab_spaces(), &ops, &context))
        return std::move(context.operand);
    return RewriteResult(std::move(context.output));
}

}  // namespace rustfmt
