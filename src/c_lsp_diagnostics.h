#ifndef MEP_C_LSP_DIAGNOSTICS_H
#define MEP_C_LSP_DIAGNOSTICS_H

#include "c_lsp_include.h"
#include "c_ast_node.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum CLspDiagSeverity {
    C_LSP_DIAG_ERROR = 1,
    C_LSP_DIAG_WARNING = 2,
    C_LSP_DIAG_HINT = 4,
} CLspDiagSeverity;

typedef struct CLspDiag {
    int line, start, end;
    CLspDiagSeverity severity;
    const char *code;
    Str message;
} CLspDiag;

typedef ARRAY(CLspDiag) CLspDiags;

// The code must remain valid until the diagnostic list is released.
void c_lsp_diag_add(CLspDiags *list, CPos start, int end, CLspDiagSeverity severity, const char *code, StrView message);
// Append a diagnostic, transferring ownership of message.
void c_lsp_diag_take(CLspDiags *list, CPos start, int end, CLspDiagSeverity severity, const char *code, Str message);
void c_lsp_diags_sort(CLspDiags *list);
void c_lsp_diags_free(CLspDiags *list);
void c_lsp_report_parse_errors(CLspDiags *list, const CAstFrontend *frontend);
void c_lsp_report_directives(CLspDiags *list, const CAstFrontend *frontend, const CLspIncludes *includes);
void c_lsp_report_line_lengths(CLspDiags *list, const StrView *lines, size_t count, int limit);
void c_lsp_check_record_definitions(CLspDiags *list, const CNode *declaration);
void c_lsp_check_condition(CLspDiags *list, const CNode *condition, const char *keyword);
void c_lsp_check_empty_if(CLspDiags *list, const CNode *statement);
void c_lsp_check_bitwise_precedence(CLspDiags *list, const CNode *expression);
void c_lsp_check_self_assignment(CLspDiags *list, const CNode *expression);
void c_lsp_check_character_literal(CLspDiags *list, const CNode *expression);

// Analyzer entry point used by the C wire server and the C++ compatibility API.
void c_lsp_analyze_diagnostics(const StrView *lines, size_t count, StrView directory, StrView filename,
                               int max_line_length, CLspDiags *out);

#ifdef __cplusplus
}
#endif
#endif
