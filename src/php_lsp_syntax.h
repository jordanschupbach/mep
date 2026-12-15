#ifndef MEP_PHP_LSP_SYNTAX_H
#define MEP_PHP_LSP_SYNTAX_H

#include "base/defaults.h"
#include "php_lex.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct PhpLspRange {
    int line MEP_DEFAULT(0);
    int col MEP_DEFAULT(0);
    int end_line MEP_DEFAULT(0);
    int end_col MEP_DEFAULT(0);
} PhpLspRange;

typedef struct TSTree TSTree;

typedef struct {
    PhpLspRange range;
    const char *code;
    Str message;
} PhpSyntaxDiagnostic;
typedef ARRAY(PhpSyntaxDiagnostic) PhpSyntaxDiagnostics;

typedef struct {
    int start_line, end_line;
    const char *kind;
} PhpSyntaxFold;
typedef ARRAY(PhpSyntaxFold) PhpSyntaxFolds;

typedef struct {
    PhpLspRange range;
    Str text;
} PhpTextEdit;
typedef ARRAY(PhpTextEdit) PhpTextEdits;

TSTree *php_lsp_parse(StrView source);
PhpSyntaxDiagnostics php_lsp_syntax_diagnostics(const TSTree *tree, const StrView *lines, size_t count);
PhpSyntaxDiagnostics php_lsp_php_lint(const StrView *lines, size_t count);
void php_lsp_syntax_diagnostics_free(PhpSyntaxDiagnostics *diagnostics);
Str php_lsp_format_diagnostic(StrView path, const PhpLspRange *range, int severity, StrView code, StrView message);
bool php_lsp_diagnostic_fails(int severity);
PhpSyntaxFolds php_lsp_folds(const PhpTokens *tokens);
void php_lsp_folds_free(PhpSyntaxFolds *folds);
PhpTextEdits php_lsp_format_edits(const StrView *lines, size_t count, int indent, int first, int last, Str *error);
void php_lsp_text_edits_free(PhpTextEdits *edits);

#ifdef __cplusplus
}
#endif
#endif
