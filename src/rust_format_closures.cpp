// rust_format_closures.cpp -- rustfmt's closures.rs
// Ported from rustfmt (rust-lang/rust 1.97.1 src/tools/rustfmt, MIT OR Apache-2.0).
// See rust_format_internal.h for the conventions.
//
// This module is pretty messy because of the rules around closures and blocks:
//   * if there is a return type, then there must be braces,
//   * given a closure with braces, whether that is parsed to give an inner block
//     or not depends on if there is a return type and if there are statements
//     in that block,
//   * if the first expression in the body ends with a block (i.e., is a
//     statement without needing a semi-colon), then adding or removing braces
//     can change whether it is treated as an expression or statement.
#include "rust_format_internal.h"
#include "rust_format_closure_core.h"

namespace rustfmt {

namespace {

RewriteResult rewrite_closure_with_block(const rust::Expr* body, std::string_view prefix,
                                         const RewriteContext& context, Shape shape);
RewriteResult rewrite_closure_expr(const rust::Expr* expr, std::string_view prefix, const RewriteContext& context,
                                   Shape shape);
RewriteResult rewrite_closure_block(const rust::Expr* block, std::string_view prefix, const RewriteContext& context,
                                    Shape shape);
bool is_block_closure_forced(const RewriteContext& context, const rust::Expr* expr);
RustFormatExprView closure_expr_view(const void* opaque) {
    const auto& expr = *static_cast<const rust::Expr*>(opaque);
    return {expr.lhs, nullptr, nullptr, static_cast<RustAstExprKind>(expr.kind), false};
}

std::string concat_prefix(std::string_view prefix, std::string_view rest) {
    std::string s(prefix);
    s.push_back(' ');
    s += rest;
    return s;
}

// Figure out if a block is necessary.
bool needs_block(const rust::Block* block, bool has_label, std::string_view prefix, const RewriteContext& context) {
    bool has_attributes = false;
    if (!block->stmts.empty()) {
        const rust::AttrVec* attrs = get_attrs_from_stmt(block->stmts.front());
        has_attributes = attrs && !attrs->empty();
    }

    return rust_format_closure_needs_block(block->stmts.size(), is_unsafe_block(block), has_attributes, has_label,
        sv_make(prefix.data(), prefix.size()), [](const void* ctx, const void* node) {
            return block_contains_comment(*static_cast<const RewriteContext*>(ctx),
                                          static_cast<const rust::Block*>(node));
        }, &context, block);
}

const rust::Expr* get_inner_expr(const rust::Expr* expr, std::string_view prefix, const RewriteContext& context) {
    struct Context {
        std::string_view prefix;
        const RewriteContext& rewrite;
    } state{prefix, context};
    const void* inner = rust_format_unwrap_closure(expr, [](const void* data, const void* node) -> const void* {
        const auto& c = *static_cast<const Context*>(data);
        const auto& e = *static_cast<const rust::Expr*>(node);
        if (e.kind != rust::ExprKind::Block) return nullptr;
        const rust::Block* block = e.block;
        if (needs_block(block, e.has_label, c.prefix, c.rewrite) || block->stmts.empty()) return nullptr;
        return stmt_expr(block->stmts.front());
    }, &state);
    return static_cast<const rust::Expr*>(inner);
}

RewriteResult try_rewrite_without_block(const rust::Expr* expr_in, std::string_view prefix,
                                        const RewriteContext& context, Shape shape, Shape body_shape) {
    const rust::Expr* expr = get_inner_expr(expr_in, prefix, context);

    if (is_block_closure_forced(context, expr)) return rewrite_closure_with_block(expr, prefix, context, shape);
    return rewrite_closure_expr(expr, prefix, context, body_shape);
}

// Rewrite closure with a single expression wrapping its body with block.
// || { #[attr] foo() } -> Block { #[attr] foo() }
RewriteResult rewrite_closure_with_block(const rust::Expr* body, std::string_view prefix,
                                         const RewriteContext& context, Shape shape) {
    const rust::Expr* left_most = left_most_sub_expr(body);
    if (rust_format_closure_veto_wrap(static_cast<RustAstExprKind>(body->kind),
                                      static_cast<RustAstExprKind>(left_most->kind))) {
        return Err(RewriteError::unknown());
    }

    rust::Stmt* stmt = context.arena().make<rust::Stmt>();
    stmt->kind = rust::StmtKind::Expr;
    stmt->expr = const_cast<rust::Expr*>(body);  // NOLINT: the synthetic block only reads it
    stmt->span = body->span;
    rust::Block* block = context.arena().make<rust::Block>();
    block->stmts.push_back(stmt);
    block->rules = rust::BlockCheckMode::Default;
    block->span = body->attrs.empty() ? body->span : body->attrs.front().span.to(body->span);

    RewriteResult block_str =
        rewrite_block_with_visitor(context, "", block, &body->attrs, nullptr, shape, false);
    if (!block_str) return block_str;
    return concat_prefix(prefix, *block_str);
}

// Rewrite closure with a single expression without wrapping its body with block.
RewriteResult rewrite_closure_expr(const rust::Expr* expr, std::string_view prefix, const RewriteContext& context,
                                   Shape shape) {
    // When rewriting closure's body without block, we require it to fit in a single line
    // unless it is a block-like expression or we are inside macro call.
    // (force_multiline_blocks is false: non-default config: force_multiline_blocks)
    bool veto_multiline = !rust_format_closure_allow_multiline(expr, closure_expr_view) && !context.inside_macro();
    RewriteResult rw = rewrite_result(context, expr, shape);
    if (!rw) return rw;
    if (veto_multiline && contains(*rw, '\n')) return Err(RewriteError::unknown());
    return concat_prefix(prefix, *rw);
}

// Rewrite closure whose body is block.
RewriteResult rewrite_closure_block(const rust::Expr* block, std::string_view prefix, const RewriteContext& context,
                                    Shape shape) {
    RewriteResult rw = rewrite_result(context, block, shape);
    if (!rw) return rw;
    return concat_prefix(prefix, *rw);
}

// Return type is (prefix, extra_offset)
Expected<std::pair<std::string, size_t>> rewrite_closure_fn_decl(const rust::Closure* closure,
                                                                 const rust::Expr* body, Span span,
                                                                 const RewriteContext& context, Shape shape) {
    using R = Expected<std::pair<std::string, size_t>>;
    Opt lifetimes;
    if (closure->binder.present && !closure->binder.generic_params.empty()) {
        lifetimes = rewrite_bound_params(context, shape, closure->binder.generic_params);
        if (!lifetimes) return R(RewriteError::unknown());
    }

    uint8_t capture = RUST_CLOSURE_CAPTURE_REF;
    if (closure->capture == rust::CaptureBy::Value) capture = RUST_CLOSURE_CAPTURE_MOVE;
    if (closure->capture == rust::CaptureBy::Use) capture = RUST_CLOSURE_CAPTURE_USE;
    Str qualifiers = STR_INIT;
    rust_format_closure_prefix(&qualifiers, closure->binder.present,
                               lifetimes ? sv_make(lifetimes->data(), lifetimes->size()) : StrView{},
                               closure->constness.yes, closure->movability == rust::Movability::Static,
                               closure->coroutine_kind.kind, capture);
    std::string prefix(qualifiers.ptr ? qualifiers.ptr : "", qualifiers.len);
    str_free(&qualifiers);

    RustFormatShape c_shape{shape.width, {shape.indent.block_indent, shape.indent.alignment}, shape.offset};
    RustFormatShape nested, param;
    size_t failure_width;
    if (!rust_format_closure_param_shapes(c_shape, prefix.size(), &nested, &param, &failure_width))
        return R(RewriteError::exceeds({failure_width, span}));
    Shape param_shape{param.width, Indent(param.indent.block, param.indent.alignment), param.offset};
    Indent param_offset = Indent(nested.indent.block, nested.indent.alignment) + 1;
    RewriteResult ret_str = rewrite_result(context, &closure->fn_decl->output, param_shape);
    if (!ret_str) return R(ret_str.error());

    const std::vector<rust::Param*>& inputs = closure->fn_decl->inputs;
    std::vector<ListItem> item_vec = itemize_list(
        *context.snippet_provider, inputs.size(), "|", ",",
        [&](size_t i) { return span_lo_for_param(inputs[i]); },
        [&](size_t i) { return span_hi_for_param(context, inputs[i]); },
        [&](size_t i) { return rewrite_result(context, inputs[i], param_shape); },
        context.snippet_provider->span_after(span, "|"), body->span.lo, false);
    // 1 = space between parameters and return type.
    size_t horizontal_budget = sat_sub(nested.width, ret_str->size() + 1);
    DefinitiveListTactic tactic =
        definitive_tactic(item_vec, ListTactic::HorizontalVertical(), Separator::Comma, horizontal_budget);
    if (tactic == DefinitiveListTactic::Horizontal()) {
        std::optional<Shape> s = param_shape.sub_width(ret_str->size() + 1);
        if (!s) return R(RewriteError::exceeds(param_shape.exceeds(span)));
        param_shape = *s;
    }

    ListFormatting fmt(param_shape, *context.config);
    fmt.tactic(tactic).preserve_newline(true);
    RewriteResult list_str = write_list(item_vec, fmt);
    if (!list_str) return R(list_str.error());
    std::string indent = param_offset.to_string(*context.config);
    Str declaration = STR_INIT;
    size_t extra_offset = rust_format_closure_decl(
        &declaration, sv_make(prefix.data(), prefix.size()), sv_make(list_str->data(), list_str->size()),
        sv_make(ret_str->data(), ret_str->size()), sv_make(indent.data(), indent.size()));
    std::string text(declaration.ptr, declaration.len);
    str_free(&declaration);
    return R(std::make_pair(std::move(text), extra_offset));
}

bool is_block_closure_forced(const RewriteContext& context, const rust::Expr* expr) {
    return rust_format_closure_force_block(expr, context.inside_macro(),
                                           context.config->style_edition() >= StyleEdition::E2024,
                                           closure_expr_view);
}

}  // namespace

// rustfmt passes the closure's fields one by one (binder, constness, capture,
// coroutine_kind, movability, fn_decl, body); here they come as the Closure.
RewriteResult rewrite_closure(const rust::Closure* closure, Span span, const RewriteContext& context, Shape shape) {
    const rust::Expr* body = closure->body;
    auto decl = rewrite_closure_fn_decl(closure, body, span, context, shape);
    if (!decl) return Err(decl.error());
    const std::string& prefix = decl->first;
    size_t extra_offset = decl->second;
    // 1 = space between `|...|` and body.
    std::optional<Shape> body_shape_o = shape.offset_left(extra_offset);
    if (!body_shape_o) return Err(RewriteError::exceeds(shape.exceeds(span)));
    Shape body_shape = *body_shape_o;

    struct Context {
        const rust::Expr* body;
        std::string_view prefix;
        const RewriteContext& rewrite;
        Shape shape, body_shape;
        RewriteResult result;
    } state{body, prefix, context, shape, body_shape, Err(RewriteError::unknown())};
    bool block = body->kind == rust::ExprKind::Block;
    bool empty = block && body->block->stmts.empty() && !block_contains_comment(context, body->block);
    rust_format_rewrite_closure_body(block, empty, closure->fn_decl->output.is_default(), context.inside_macro(),
        [](void* data, uint8_t action) {
            auto& c = *static_cast<Context*>(data);
            switch (action) {
            case RUST_CLOSURE_EMPTY:
                c.result = rewrite_closure_block(c.body, c.prefix, c.rewrite, c.shape);
                break;
            case RUST_CLOSURE_UNWRAP:
                c.result = try_rewrite_without_block(c.body, c.prefix, c.rewrite, c.shape, c.body_shape);
                break;
            case RUST_CLOSURE_KEEP_BLOCK:
                c.result = rewrite_closure_block(c.body, c.prefix, c.rewrite, c.body_shape);
                break;
            case RUST_CLOSURE_EXPRESSION:
                c.result = rewrite_closure_expr(c.body, c.prefix, c.rewrite, c.body_shape);
                break;
            case RUST_CLOSURE_WRAP:
                c.result = rewrite_closure_with_block(c.body, c.prefix, c.rewrite, c.body_shape);
                break;
            }
            return c.result.ok();
        }, &state);
    return std::move(state.result);
}

// Rewriting closure which is placed at the end of the function call's arg.
// Returns an error if the reformatted closure 'looks bad'.
RewriteResult rewrite_last_closure(const RewriteContext& context, const rust::Expr* expr, Shape shape) {
    if (expr->kind == rust::ExprKind::Closure) {
        const rust::Closure* closure = expr->closure;
        const rust::Expr* body = closure->body;
        if (body->kind == rust::ExprKind::Block) {
            const rust::Block* block = body->block;
            if (!is_unsafe_block(block) && !context.inside_macro() && is_simple_block(context, block, &body->attrs) &&
                !body->has_label) {
                if (block->stmts.empty()) panic("rewrite_last_closure: simple block without statements");
                if (const rust::Expr* e = stmt_expr(block->stmts[0])) body = e;
            }
        }
        auto decl = rewrite_closure_fn_decl(closure, body, expr->span, context, shape);
        if (!decl) return Err(decl.error());
        const std::string& prefix = decl->first;
        size_t extra_offset = decl->second;
        // If the closure goes multi line before its body, do not overflow the closure.
        if (contains(prefix, '\n')) return Err(RewriteError::unknown());

        std::optional<Shape> body_shape_o = shape.offset_left(extra_offset);
        if (!body_shape_o) return Err(RewriteError::exceeds(shape.exceeds(expr->span)));
        Shape body_shape = *body_shape_o;

        // We force to use block for the body of the closure for certain kinds of expressions.
        if (is_block_closure_forced(context, body)) {
            RewriteResult body_str = rewrite_closure_with_block(body, prefix, context, body_shape);
            if (!body_str) return body_str;
            if (rust_format_closure_retry_inline(sv_make(body_str->data(), body_str->size()),
                                                 closure->fn_decl->output.is_default())) {
                // If the expression can fit in a single line, we need not force block
                // closure.  However, if the closure has a return type, then we must
                // keep the blocks.
                RewriteResult single_line_body_str = rewrite_closure_expr(body, prefix, context, shape);
                if (single_line_body_str && !contains(*single_line_body_str, '\n')) return single_line_body_str;
            }
            return body_str;
        }

        // When overflowing the closure which consists of a single control flow expression,
        // force to use block if its condition uses multi line.
        Opt cond = rewrite_cond(context, body, body_shape);
        bool is_multi_lined_cond = cond &&
            rust_format_closure_wrap_condition(sv_make(cond->data(), cond->size()), body_shape.width);
        if (is_multi_lined_cond) return rewrite_closure_with_block(body, prefix, context, body_shape);

        // Seems fine, just format the closure in usual manner.
        return rewrite_result(context, expr, shape);
    }
    return Err(RewriteError::unknown());
}

/// Returns `true` if the given vector of arguments has more than one `ast::ExprKind::Closure`.
bool args_have_many_closure(const std::vector<OverflowableItem>& args) {
    size_t n = 0;
    for (const OverflowableItem& it : args) {
        const rust::Expr* e = overflowable_to_expr(it);
        if (e && e->kind == rust::ExprKind::Closure) n++;
    }
    return n > 1;
}

}  // namespace rustfmt
