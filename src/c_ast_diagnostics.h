#ifndef MEP_C_AST_DIAGNOSTICS_H
#define MEP_C_AST_DIAGNOSTICS_H

#include "c_ast_frontend.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CAstParserDiagnostics {
    CAstFrontend *frontend;
    int last_error_line;
} CAstParserDiagnostics;

void c_ast_parser_diagnostics_init(CAstParserDiagnostics *diagnostics, CAstFrontend *frontend);
bool c_ast_parser_error_budget_spent(const CAstParserDiagnostics *diagnostics);
void c_ast_parser_error(CAstParserDiagnostics *diagnostics, CAstLexSpan span, const char *code, StrView message);

// Callers use the count to roll back tentative grammar attempts. The
// last reported line still participates in duplicate suppression.
size_t c_ast_parser_error_count(const CAstParserDiagnostics *diagnostics);
void c_ast_parser_truncate_errors(CAstParserDiagnostics *diagnostics, size_t count);
void c_ast_frontend_sort_errors(CAstFrontend *frontend);

#ifdef __cplusplus
}
#endif
#endif
