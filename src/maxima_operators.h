#ifndef MEP_MAXIMA_OPERATORS_H
#define MEP_MAXIMA_OPERATORS_H

#include "maxima_lex.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct MxOperatorDecl {
    StrView text, close, package;
    int lbp, rbp, prefix_bp;
    bool postfix;
    MxLexRange range;
} MxOperatorDecl;

typedef ARRAY(MxOperatorDecl) MxOperatorDecls;
typedef ARRAY(StrView) MxPackageNames;

const MxOperatorDecl *mx_package_operators(size_t *count);
// Reuse initialized arrays. Returned names and spellings borrow the tokens.
void mx_scan_loaded_packages(const MxLexToken *tokens, size_t count, MxPackageNames *out);
void mx_scan_operator_declarations(const MxLexToken *tokens, size_t count, MxOperatorDecls *out);
// Appends package operators in the table's order, once per matching entry.
void mx_append_package_operators(const MxPackageNames *names, MxOperatorDecls *out);

#ifdef __cplusplus
}
#endif

#endif
