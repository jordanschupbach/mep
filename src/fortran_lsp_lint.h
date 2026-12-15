#ifndef MEP_FORTRAN_LSP_LINT_H
#define MEP_FORTRAN_LSP_LINT_H

#include "fortran_parse_expr.h"
#include "fortran_stmt_kinds.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FortranLintDiag {
    FortranSourcePos pos, end;
    int severity;
    StrView code, message;
    bool unnecessary;
} FortranLintDiag;

typedef struct FortranLintStmt {
    FortranStmtKind kind;
    StrView label;
    int scope;
    size_t label_count;
} FortranLintStmt;

typedef struct FortranLintScope {
    FortranStmtKind kind;
    int parent;
    bool implicit_none, opaque_use, has_uses, interface_body;
} FortranLintScope;

typedef struct FortranLintRef {
    StrView name;
    int line, col, end_col, symbol, stmt;
    FortranRefContext context;
} FortranLintRef;

typedef struct FortranLintSymbol {
    StrView name;
    int line, col, end_col, scope;
    uint32_t attrs;
    bool variable, in_common, equivalenced, declared;
} FortranLintSymbol;

typedef struct FortranLintSource {
    const void *ctx;
    size_t diag_count, stmt_count, ref_count, symbol_count, line_count;
    const int *inactive_lines;
    size_t inactive_count;
    bool blind, fixed;
    FortranLintDiag (*diag)(const void *ctx, size_t index);
    FortranLintStmt (*stmt)(const void *ctx, int index);
    FortranLintScope (*scope)(const void *ctx, int index);
    FortranLintRef (*ref)(const void *ctx, size_t index);
    FortranLintSymbol (*symbol)(const void *ctx, size_t index);
    StrView (*label_ref)(const void *ctx, int stmt, size_t index, FortranSourcePos *pos);
    bool (*has_args)(const void *ctx, const FortranLintRef *ref);
    bool (*global_name)(const void *ctx, StrView name);
    StrView (*line)(const void *ctx, size_t index);
} FortranLintSource;

void fortran_lint_run(const FortranLintSource *source, void (*emit)(void *ctx, const FortranLintDiag *diag), void *ctx);

#ifdef __cplusplus
}
#endif
#endif
