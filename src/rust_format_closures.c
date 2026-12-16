// rust_format_closures.c -- rustfmt's closures.rs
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

static RfResult rewrite_closure_with_block(const Expr *body, StrView prefix, const RfCtx *context, RfShape shape);
static RfResult rewrite_closure_expr(const Expr *expr, StrView prefix, const RfCtx *context, RfShape shape);
static RfResult rewrite_closure_block(const Expr *block, StrView prefix, const RfCtx *context, RfShape shape);
static bool is_block_closure_forced(const RfCtx *context, const Expr *expr);

static RustFormatExprView closure_expr_view(const void *opaque) {
    const Expr *expr = opaque;
    RustFormatExprView v = {expr->lhs, NULL, NULL, (RustAstExprKind)expr->kind, false};
    return v;
}

static StrView concat_prefix(StrView prefix, StrView rest) { return rf_concat3(prefix, SV_LIT(" "), rest); }

static bool needs_block_comment(const void *ctx, const void *node) {
    return rf_block_contains_comment((const RfCtx *)ctx, (const Block *)node);
}

// Figure out if a block is necessary.
static bool needs_block(const Block *block, bool has_label, StrView prefix, const RfCtx *context) {
    bool has_attributes = false;
    if (block->stmts.len != 0) {
        const AttrVec *attrs = rf_get_attrs_from_stmt(block->stmts.items[0]);
        has_attributes = attrs && attrs->len != 0;
    }

    return rust_format_closure_needs_block(block->stmts.len, rf_is_unsafe_block(block), has_attributes, has_label,
                                           prefix, needs_block_comment, context, block);
}

typedef struct {
    StrView prefix;
    const RfCtx *rewrite;
} InnerExprEnv;

static const void *inner_expr_unwrap(const void *data, const void *node) {
    const InnerExprEnv *c = data;
    const Expr *e = node;
    if (e->kind != RUST_AST_EXPR_Block) return NULL;
    const Block *block = e->block;
    if (needs_block(block, e->has_label, c->prefix, c->rewrite) || block->stmts.len == 0) return NULL;
    return rf_stmt_expr(block->stmts.items[0]);
}

static const Expr *get_inner_expr(const Expr *expr, StrView prefix, const RfCtx *context) {
    InnerExprEnv state = {prefix, context};
    const void *inner = rust_format_unwrap_closure(expr, inner_expr_unwrap, &state);
    return (const Expr *)inner;
}

static RfResult try_rewrite_without_block(const Expr *expr_in, StrView prefix, const RfCtx *context, RfShape shape,
                                          RfShape body_shape) {
    const Expr *expr = get_inner_expr(expr_in, prefix, context);

    if (is_block_closure_forced(context, expr)) return rewrite_closure_with_block(expr, prefix, context, shape);
    return rewrite_closure_expr(expr, prefix, context, body_shape);
}

// Rewrite closure with a single expression wrapping its body with block.
// || { #[attr] foo() } -> Block { #[attr] foo() }
static RfResult rewrite_closure_with_block(const Expr *body, StrView prefix, const RfCtx *context, RfShape shape) {
    const Expr *left_most = rf_left_most_sub_expr(body);
    if (rust_format_closure_veto_wrap((RustAstExprKind)body->kind, (RustAstExprKind)left_most->kind)) {
        return rf_err_unknown();
    }

    Arena *arena = rf_ctx_arena(context);
    Stmt *stmt = arena_calloc(arena, 1, sizeof(Stmt));
    stmt->kind = RUST_AST_STMT_Expr;
    stmt->expr = (Expr *)(uintptr_t)body;  // the synthetic block only reads it
    stmt->span = body->span;
    Block *block = arena_calloc(arena, 1, sizeof(Block));
    arena_push(arena, &block->stmts, stmt);
    block->rules = BlockCheckMode_Default;
    block->span = body->attrs.len == 0 ? body->span : span_to(body->attrs.items[0].span, body->span);

    RfResult block_str = rf_rewrite_block_with_visitor(context, SV_LIT(""), block, &body->attrs, NULL, shape, false);
    if (!block_str.ok) return block_str;
    return rf_ok(concat_prefix(prefix, block_str.v));
}

// Rewrite closure with a single expression without wrapping its body with block.
static RfResult rewrite_closure_expr(const Expr *expr, StrView prefix, const RfCtx *context, RfShape shape) {
    // When rewriting closure's body without block, we require it to fit in a single line
    // unless it is a block-like expression or we are inside macro call.
    // (force_multiline_blocks is false: non-default config: force_multiline_blocks)
    bool veto_multiline = !rust_format_closure_allow_multiline(expr, closure_expr_view) && !rf_ctx_inside_macro(context);
    RfResult rw = rf_rewrite_expr(context, expr, shape);
    if (!rw.ok) return rw;
    if (veto_multiline && rf_contains_char(rw.v, '\n')) return rf_err_unknown();
    return rf_ok(concat_prefix(prefix, rw.v));
}

// Rewrite closure whose body is block.
static RfResult rewrite_closure_block(const Expr *block, StrView prefix, const RfCtx *context, RfShape shape) {
    RfResult rw = rf_rewrite_expr(context, block, shape);
    if (!rw.ok) return rw;
    return rf_ok(concat_prefix(prefix, rw.v));
}

// Return type is (prefix, extra_offset)
typedef struct {
    StrView prefix;
    size_t extra_offset;
} ClosureDecl;
RF_RESULT_TYPE(ClosureDeclResult, ClosureDecl);

static ClosureDeclResult decl_err(RfRewriteError e) {
    ClosureDeclResult r;
    r.ok = false;
    r.v.prefix = sv_make("", 0);
    r.v.extra_offset = 0;
    r.err = e;
    return r;
}

typedef struct {
    const RfCtx *context;
    const ParamPtrVec *inputs;
    RfShape param_shape;
} ClosureParamsEnv;

static uint32_t closure_param_lo(void *env, size_t i) {
    ClosureParamsEnv *e = env;
    return rf_span_lo_for_param(e->inputs->items[i]);
}

static uint32_t closure_param_hi(void *env, size_t i) {
    ClosureParamsEnv *e = env;
    return rf_span_hi_for_param(e->context, e->inputs->items[i]);
}

static RfResult closure_param_item(void *env, size_t i) {
    ClosureParamsEnv *e = env;
    return rf_rewrite_param(e->context, e->inputs->items[i], e->param_shape);
}

static ClosureDeclResult rewrite_closure_fn_decl(const Closure *closure, const Expr *body, Span span,
                                                 const RfCtx *context, RfShape shape) {
    RfOpt lifetimes = rf_none();
    if (closure->binder.present && closure->binder.generic_params.len != 0) {
        lifetimes = rf_rewrite_bound_params(context, shape, &closure->binder.generic_params);
        if (!lifetimes.has) return decl_err(rf_error_unknown());
    }

    uint8_t capture = RUST_CLOSURE_CAPTURE_REF;
    if (closure->capture == CaptureBy_Value) capture = RUST_CLOSURE_CAPTURE_MOVE;
    if (closure->capture == CaptureBy_Use) capture = RUST_CLOSURE_CAPTURE_USE;
    Str qualifiers = STR_INIT;
    StrView no_lifetimes = {NULL, 0};
    rust_format_closure_prefix(&qualifiers, closure->binder.present, lifetimes.has ? lifetimes.v : no_lifetimes,
                               closure->constness.yes, closure->movability == Movability_Static,
                               closure->coroutine_kind.kind, capture);
    StrView prefix = rf_take_str(&qualifiers);

    RustFormatShape c_shape = {shape.width, {shape.indent.block_indent, shape.indent.alignment}, shape.offset};
    RustFormatShape nested, param;
    size_t failure_width;
    if (!rust_format_closure_param_shapes(c_shape, prefix.len, &nested, &param, &failure_width))
        return decl_err(rf_error_exceeds(failure_width, span));
    RfShape param_shape = {param.width, rf_indent_new(param.indent.block, param.indent.alignment), param.offset};
    RfIndent param_offset = rf_indent_add_usize(rf_indent_new(nested.indent.block, nested.indent.alignment), 1);
    RfResult ret_str = rf_rewrite_fn_ret_ty(context, &closure->fn_decl->output, param_shape);
    if (!ret_str.ok) return decl_err(ret_str.err);

    const ParamPtrVec *inputs = &closure->fn_decl->inputs;
    ClosureParamsEnv env = {context, inputs, param_shape};
    RfListItemVec item_vec = rf_itemize_list(context->snippet_provider, inputs->len, SV_LIT("|"), SV_LIT(","),
                                             closure_param_lo, closure_param_hi, closure_param_item, &env,
                                             rf_sp_span_after(context->snippet_provider, span, SV_LIT("|")),
                                             body->span.lo, false);
    // 1 = space between parameters and return type.
    size_t horizontal_budget = rf_sat_sub(nested.width, ret_str.v.len + 1);
    RfDefinitiveListTactic tactic = rf_definitive_tactic(item_vec.items, item_vec.len,
                                                         rf_lt(RF_LT_HORIZONTAL_VERTICAL), RF_SEPARATOR_COMMA,
                                                         horizontal_budget);
    if (rf_dlt_eq(tactic, rf_dlt(RF_DLT_HORIZONTAL))) {
        RfOptShape s = rf_shape_sub_width(param_shape, ret_str.v.len + 1);
        if (!s.has) return decl_err(rf_shape_exceeds(param_shape, span));
        param_shape = s.v;
    }

    RfListFormatting fmt = rf_list_formatting_new(param_shape, context->config);
    fmt.tactic = tactic;
    fmt.preserve_newline = true;
    RfResult list_str = rf_write_list(&item_vec, &fmt);
    if (!list_str.ok) return decl_err(list_str.err);
    StrView indent = rf_indent_to_string(param_offset, context->config);
    Str declaration = STR_INIT;
    size_t extra_offset = rust_format_closure_decl(&declaration, prefix, list_str.v, ret_str.v, indent);
    StrView text = rf_take_str(&declaration);
    ClosureDeclResult r;
    r.ok = true;
    r.v.prefix = text;
    r.v.extra_offset = extra_offset;
    r.err = rf_error_unknown();
    return r;
}

static bool is_block_closure_forced(const RfCtx *context, const Expr *expr) {
    return rust_format_closure_force_block(expr, rf_ctx_inside_macro(context),
                                           rf_config_style_edition(context->config) >= RF_STYLE_2024,
                                           closure_expr_view);
}

typedef struct {
    const Expr *body;
    StrView prefix;
    const RfCtx *rewrite;
    RfShape shape, body_shape;
    RfResult result;
} ClosureBodyCtx;

static bool closure_body_rewrite(void *data, uint8_t action) {
    ClosureBodyCtx *c = data;
    switch (action) {
    case RUST_CLOSURE_EMPTY:
        c->result = rewrite_closure_block(c->body, c->prefix, c->rewrite, c->shape);
        break;
    case RUST_CLOSURE_UNWRAP:
        c->result = try_rewrite_without_block(c->body, c->prefix, c->rewrite, c->shape, c->body_shape);
        break;
    case RUST_CLOSURE_KEEP_BLOCK:
        c->result = rewrite_closure_block(c->body, c->prefix, c->rewrite, c->body_shape);
        break;
    case RUST_CLOSURE_EXPRESSION:
        c->result = rewrite_closure_expr(c->body, c->prefix, c->rewrite, c->body_shape);
        break;
    case RUST_CLOSURE_WRAP:
        c->result = rewrite_closure_with_block(c->body, c->prefix, c->rewrite, c->body_shape);
        break;
    default: break;
    }
    return c->result.ok;
}

// rustfmt passes the closure's fields one by one (binder, constness, capture,
// coroutine_kind, movability, fn_decl, body); here they come as the Closure.
RfResult rf_rewrite_closure(const Closure *closure, Span span, const RfCtx *context, RfShape shape) {
    const Expr *body = closure->body;
    ClosureDeclResult decl = rewrite_closure_fn_decl(closure, body, span, context, shape);
    if (!decl.ok) return rf_err(decl.err);
    StrView prefix = decl.v.prefix;
    size_t extra_offset = decl.v.extra_offset;
    // 1 = space between `|...|` and body.
    RfOptShape body_shape_o = rf_shape_offset_left(shape, extra_offset);
    if (!body_shape_o.has) return rf_err(rf_shape_exceeds(shape, span));
    RfShape body_shape = body_shape_o.v;

    ClosureBodyCtx state;
    state.body = body;
    state.prefix = prefix;
    state.rewrite = context;
    state.shape = shape;
    state.body_shape = body_shape;
    state.result = rf_err_unknown();
    bool block = body->kind == RUST_AST_EXPR_Block;
    bool empty = block && body->block->stmts.len == 0 && !rf_block_contains_comment(context, body->block);
    rust_format_rewrite_closure_body(block, empty, fn_ret_ty_is_default(&closure->fn_decl->output),
                                     rf_ctx_inside_macro(context), closure_body_rewrite, &state);
    return state.result;
}

// Rewriting closure which is placed at the end of the function call's arg.
// Returns an error if the reformatted closure 'looks bad'.
RfResult rf_rewrite_last_closure(const RfCtx *context, const Expr *expr, RfShape shape) {
    if (expr->kind == RUST_AST_EXPR_Closure) {
        const Closure *closure = expr->closure;
        const Expr *body = closure->body;
        if (body->kind == RUST_AST_EXPR_Block) {
            const Block *block = body->block;
            if (!rf_is_unsafe_block(block) && !rf_ctx_inside_macro(context) &&
                rf_is_simple_block(context, block, &body->attrs) && !body->has_label) {
                if (block->stmts.len == 0) rf_panic("rewrite_last_closure: simple block without statements", 0);
                const Expr *e = rf_stmt_expr(block->stmts.items[0]);
                if (e) body = e;
            }
        }
        ClosureDeclResult decl = rewrite_closure_fn_decl(closure, body, expr->span, context, shape);
        if (!decl.ok) return rf_err(decl.err);
        StrView prefix = decl.v.prefix;
        size_t extra_offset = decl.v.extra_offset;
        // If the closure goes multi line before its body, do not overflow the closure.
        if (rf_contains_char(prefix, '\n')) return rf_err_unknown();

        RfOptShape body_shape_o = rf_shape_offset_left(shape, extra_offset);
        if (!body_shape_o.has) return rf_err(rf_shape_exceeds(shape, expr->span));
        RfShape body_shape = body_shape_o.v;

        // We force to use block for the body of the closure for certain kinds of expressions.
        if (is_block_closure_forced(context, body)) {
            RfResult body_str = rewrite_closure_with_block(body, prefix, context, body_shape);
            if (!body_str.ok) return body_str;
            if (rust_format_closure_retry_inline(body_str.v, fn_ret_ty_is_default(&closure->fn_decl->output))) {
                // If the expression can fit in a single line, we need not force block
                // closure.  However, if the closure has a return type, then we must
                // keep the blocks.
                RfResult single_line_body_str = rewrite_closure_expr(body, prefix, context, shape);
                if (single_line_body_str.ok && !rf_contains_char(single_line_body_str.v, '\n'))
                    return single_line_body_str;
            }
            return body_str;
        }

        // When overflowing the closure which consists of a single control flow expression,
        // force to use block if its condition uses multi line.
        RfOpt cond = rf_rewrite_cond(context, body, body_shape);
        bool is_multi_lined_cond = cond.has && rust_format_closure_wrap_condition(cond.v, body_shape.width);
        if (is_multi_lined_cond) return rewrite_closure_with_block(body, prefix, context, body_shape);

        // Seems fine, just format the closure in usual manner.
        return rf_rewrite_expr(context, expr, shape);
    }
    return rf_err_unknown();
}

/// Returns `true` if the given vector of arguments has more than one `ast::ExprKind::Closure`.
bool rf_args_have_many_closure(const RfRwNodeVec *args) {
    size_t n = 0;
    for (size_t i = 0; i < args->len; i++) {
        const Expr *e = rf_overflowable_to_expr(&args->items[i]);
        if (e && e->kind == RUST_AST_EXPR_Closure) n++;
    }
    return n > 1;
}
