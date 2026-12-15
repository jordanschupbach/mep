#ifndef MEP_APL_LSP_DIAGNOSTICS_H
#define MEP_APL_LSP_DIAGNOSTICS_H

#include "apl_control.h"
#include "apl_lex.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum AplDiagnosticSeverity {
    APL_DIAGNOSTIC_ERROR = 1,
    APL_DIAGNOSTIC_WARNING = 2,
    APL_DIAGNOSTIC_INFORMATION = 3,
    APL_DIAGNOSTIC_HINT = 4,
} AplDiagnosticSeverity;

bool apl_lsp_diagnostic_fails(AplDiagnosticSeverity severity);
/** @brief Returns owned lint output. Line and column are zero-based. */
Str apl_lsp_format_diagnostic(StrView path, int line, int column, AplDiagnosticSeverity severity,
                              StrView message, StrView code);

typedef struct AplControlDiagnostic {
    bool closes;
    Str message;
} AplControlDiagnostic;

/** @brief Validates a non-opening keyword. The caller frees the returned message.
 * end_in_scope says whether an :End may close the top frame. The top frame may be NULL.
 */
AplControlDiagnostic apl_lsp_check_control(StrView word, StrView spelling, const AplControlPair *top,
                                           StrView top_spelling, int top_line, bool end_in_scope, bool in_loop);
Str apl_lsp_unclosed_control(const AplControlPair *pair, StrView spelling, StrView where);

typedef struct AplTokenIssue {
    int end_col;
    AplDiagnosticSeverity severity;
    const char *code;
    Str message;
} AplTokenIssue;

typedef struct AplTokenIssues {
    AplTokenIssue items[2];  // An assignment can lack both a name and a value.
    size_t count;
} AplTokenIssues;

/** @brief Diagnoses an individual token in its statement context.
 * The caller frees messages with apl_lsp_token_issues_free.
 */
AplTokenIssues apl_lsp_token_issues(const AplToken *token, const AplToken *next,
                                  bool first_on_line, bool at_statement_start, bool in_dfn);
void apl_lsp_token_issues_free(AplTokenIssues *issues);

#ifdef __cplusplus
}
#endif
#endif
