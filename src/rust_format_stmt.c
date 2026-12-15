// Statement formatting ported from rustfmt (MIT OR Apache-2.0).
#include "rust_format_stmt.h"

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
