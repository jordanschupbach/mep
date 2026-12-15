#ifndef MEP_NIX_PARSE_SEMANTIC_H
#define MEP_NIX_PARSE_SEMANTIC_H

#include "nix_parse_ast.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct NixParseSemantics {
    NixAst *ast;
    StrView source, origin;
    void *context;
    void (*error)(void *context, int pos, int start, int end, const char *code, StrView message);
    int (*symbol_rank)(void *context, StrView name);
} NixParseSemantics;

void nix_parse_record_binding(const NixParseSemantics *sem, NixAstNode *attrs, NixAstBinding binding);
void nix_parse_validate_formals(const NixParseSemantics *sem, const NixAstNode *lambda, int pos);
void nix_parse_line_col(StrView source, int offset, int *line, int *col);

#ifdef __cplusplus
}
#endif
#endif
