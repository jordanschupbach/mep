#ifndef RUST_FORMAT_STMT_H
#define RUST_FORMAT_STMT_H

#include "rust_ast_kinds.h"

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool (*local)(void* context);
    bool (*expr)(void* context, size_t width, bool subexpression);
    void (*semicolon)(void* context);
    void (*exceeds_width)(void* context);
    void (*restore_comments)(void* context);
} RustFormatStatementOps;

bool rust_format_last_expression(RustAstStmtKind statement, RustAstExprKind expression, bool last);
void rust_format_statement(RustAstStmtKind statement, RustAstExprKind expression, bool last,
                           bool modern_style, bool trailing_semicolon, size_t width,
                           const RustFormatStatementOps* ops, void* context);

#ifdef __cplusplus
}
#endif

#endif
