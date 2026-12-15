#ifndef MEP_FORTRAN_PARSE_STATEMENT_H
#define MEP_FORTRAN_PARSE_STATEMENT_H

#include "fortran_parse_dispatch.h"
#include "fortran_parse_entities.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { FORTRAN_STATEMENT_EXPRESSION_LIMIT = 400 };

typedef ARRAY(FortranExprToken) FortranStatementTokens;

typedef struct FortranParsedStatement {
    FortranStmtKind kind;
    size_t first;
    FortranStatementTokens tokens;
    bool tokens_changed;
    StrList token_text;
    FortranParsedEntities entities, dummies;
    FortranParsedReferences references;
    Str type, unit_name, unit_spelling, unit_prefix, unit_type, unit_result, unit_parent, end_of, group, do_label;
    Str construct, error;
    FortranSourcePos unit_pos, unit_end, construct_pos, error_pos;
    uint32_t attrs;
    bool has_args, use_intrinsic, use_only, abstract, generic_spec;
    bool implicit_none, implicit_none_external, has_construct;
} FortranParsedStatement;

/* Result token views borrow the input until the result is freed. */
bool fortran_statement_read(FortranExprTokens tokens, size_t first, FortranSourcePos end,
                            bool fixed, bool lenient, FortranParsedStatement *result);
void fortran_statement_free(FortranParsedStatement *result);

#ifdef __cplusplus
}
#endif
#endif
