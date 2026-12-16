// Statement formatting ported from rustfmt (MIT OR Apache-2.0).
#include "rust_format_stmt.h"

#include "rust_format_internal.h"

static bool control_transfer(RustAstExprKind expression) {
    return expression == RUST_AST_EXPR_Ret || expression == RUST_AST_EXPR_Continue ||
           expression == RUST_AST_EXPR_Break;
}

bool rust_format_last_expression(RustAstStmtKind statement, RustAstExprKind expression, bool last) {
    return last && statement == RUST_AST_STMT_Expr && !control_transfer(expression);
}

static bool include_semicolon(RustAstExprKind expression, bool last, bool trailing) {
    switch (expression) {
    case RUST_AST_EXPR_While:
    case RUST_AST_EXPR_Loop:
    case RUST_AST_EXPR_ForLoop:
        return false;
    default:
        return !control_transfer(expression) || trailing || !last;
    }
}

void rust_format_statement(RustAstStmtKind statement, RustAstExprKind expression, bool last,
                           bool modern_style, bool trailing_semicolon, size_t width,
                           const RustFormatStatementOps* ops, void* context) {
    if (statement == RUST_AST_STMT_Let) {
        if (ops->local(context)) ops->restore_comments(context);
        return;
    }
    if (statement != RUST_AST_STMT_Expr && statement != RUST_AST_STMT_Semi) return;
    bool last_expr = rust_format_last_expression(statement, expression, last);
    bool semicolon = statement == RUST_AST_STMT_Semi && include_semicolon(expression, last_expr, trailing_semicolon);
    if (semicolon && width == 0) {
        ops->exceeds_width(context);
        return;
    }
    if (!ops->expr(context, width - (size_t)semicolon, modern_style && last_expr)) return;
    if (semicolon) ops->semicolon(context);
    ops->restore_comments(context);
}

// ===========================================================================
// rustfmt's stmt.rs (was rust_format_stmt.cpp).
// Ported from rustfmt (rust-lang/rust 1.97.1 src/tools/rustfmt, MIT OR Apache-2.0).
// See rust_format_internal.h for the conventions.

// impl Spanned for Stmt
Span rf_spanned_stmtw(const RfStmtW *s) { return rf_spanned_stmt(s->inner); }

const Item *rf_stmtw_to_item(const RfStmtW *s) {
    if (s->inner->kind == RUST_AST_STMT_Item) return s->inner->item;
    return NULL;
}

RfOptStmtW rf_stmtw_from_simple_block(const RfCtx *ctx, const Block *block, const AttrVec *attrs) {
    RfOptStmtW r;
    if (rf_is_simple_block(ctx, block, attrs)) {
        const Stmt *inner = block->stmts.items[0];
        // Simple blocks only contain one expr and no stmts
        bool is_last = true;
        r.has = true;
        r.v = rf_stmtw_from_ast_node(inner, is_last);
        return r;
    }
    r.has = false;
    r.v = rf_stmtw_from_ast_node(NULL, false);
    return r;
}

RfStmtWVec rf_stmtw_from_ast_nodes(const StmtPtrVec *stmts) {
    RfStmtWVec result = {NULL, 0, 0};
    for (size_t i = 0; i < stmts->len; i++)
        rf_push(&result, rf_stmtw_from_ast_node(stmts->items[i], i + 1 == stmts->len));
    return result;
}

bool rf_stmtw_is_empty(const RfStmtW *s) { return s->inner->kind == RUST_AST_STMT_Empty; }

bool rf_stmtw_is_last_expr(const RfStmtW *s) {
    const Stmt *stmt = rf_stmtw_as_ast_node(s);
    ExprKind expression = stmt->kind == RUST_AST_STMT_Expr ? stmt->expr->kind : (ExprKind)RUST_AST_EXPR_Dummy;
    return rust_format_last_expression((RustAstStmtKind)stmt->kind, (RustAstExprKind)expression, s->is_last);
}

typedef struct {
    const RfCtx *ctx;
    const Stmt *stmt;
    RfShape shape;
    RfResult result;
} StmtRewrite;

static bool stmt_op_local(void *opaque) {
    StmtRewrite *c = opaque;
    c->result = rf_rewrite_local(c->ctx, c->stmt->local, c->shape);
    return c->result.ok;
}

static bool stmt_op_expr(void *opaque, size_t width, bool subexpression) {
    StmtRewrite *c = opaque;
    RfShape shape = c->shape;
    shape.width = width;
    RfExprType type = subexpression ? RF_EXPR_TYPE_SUB_EXPRESSION : RF_EXPR_TYPE_STATEMENT;
    c->result = rf_format_expr(c->stmt->expr, type, c->ctx, shape);
    return c->result.ok;
}

static void stmt_op_semicolon(void *opaque) {
    StmtRewrite *c = opaque;
    c->result.v = rf_concat(c->result.v, SV_LIT(";"));
}

static void stmt_op_exceeds_width(void *opaque) {
    StmtRewrite *c = opaque;
    c->result = rf_err(rf_error_exceeds(c->shape.width, rf_spanned_expr(c->stmt->expr)));
}

static void stmt_op_restore_comments(void *opaque) {
    StmtRewrite *c = opaque;
    c->result = rf_ok(rf_recover_comment_removed(c->result.v, rf_spanned_stmt(c->stmt), c->ctx));
}

RfResult rf_rewrite_stmtw(const RfCtx *ctx, const RfStmtW *s, RfShape shape) {
    const Stmt *stmt = rf_stmtw_as_ast_node(s);
    ExprKind expression = stmt->kind == RUST_AST_STMT_Expr || stmt->kind == RUST_AST_STMT_Semi
        ? stmt->expr->kind : (ExprKind)RUST_AST_EXPR_Dummy;
    StmtRewrite context;
    context.ctx = ctx;
    context.stmt = stmt;
    context.shape = shape;
    context.result = rf_err_unknown();
    static const RustFormatStatementOps ops = {
        stmt_op_local, stmt_op_expr, stmt_op_semicolon, stmt_op_exceeds_width, stmt_op_restore_comments,
    };
    rust_format_statement((RustAstStmtKind)stmt->kind, (RustAstExprKind)expression, s->is_last,
                          rf_config_style_edition(ctx->config) >= RF_STYLE_2024,
                          rf_config_trailing_semicolon(ctx->config), shape.width, &ops, &context);
    return context.result;
}
