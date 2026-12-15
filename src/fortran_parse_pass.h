#ifndef MEP_FORTRAN_PARSE_PASS_H
#define MEP_FORTRAN_PARSE_PASS_H

#include "fortran_parse_structure.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FortranStatementInput {
    size_t token_count;
    StrView label;
    FortranSourcePos label_pos;
} FortranStatementInput;

typedef struct FortranStatementFailure {
    Str message;
    FortranSourcePos pos;
    FortranStmtKind kind;
} FortranStatementFailure;

typedef struct FortranStatementPassOps {
    FortranStatementInput (*input)(void *ctx, size_t index);
    bool (*parse)(void *ctx, size_t index, bool lenient, FortranStatementFailure *failure);
    void (*discard)(void *ctx, size_t index);
    FortranStructureStmt (*structure_view)(void *ctx, size_t index);
    void (*structure_result)(void *ctx, size_t index, FortranStmtKind kind, int construct);
    void (*constructs)(void *ctx, const FortranConstruct *constructs, size_t count);
    FortranStructureDiag diagnostic;
} FortranStatementPassOps;

void fortran_statement_pass(size_t count, bool unresolved_include, const FortranStatementPassOps *ops, void *ctx);

#ifdef __cplusplus
}
#endif
#endif
