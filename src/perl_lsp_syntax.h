#ifndef MEP_PERL_LSP_SYNTAX_H
#define MEP_PERL_LSP_SYNTAX_H

#include "base/array.h"
#include "base/defaults.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TSTree TSTree;

typedef struct PerlLspRange {
    int line MEP_DEFAULT(0);
    int col MEP_DEFAULT(0);
    int end_line MEP_DEFAULT(0);
    int end_col MEP_DEFAULT(0);
} PerlLspRange;

typedef struct PerlSyntaxDiagnostic {
    PerlLspRange range;
    const char *code;
    Str message;
} PerlSyntaxDiagnostic;

typedef ARRAY(PerlSyntaxDiagnostic) PerlSyntaxDiagnostics;

typedef struct PerlSyntaxFold {
    int start_line, end_line;
    const char *kind;
} PerlSyntaxFold;

typedef ARRAY(PerlSyntaxFold) PerlSyntaxFolds;

typedef struct PerlFormatEdit {
    PerlLspRange range;
    Str text;
} PerlFormatEdit;

typedef ARRAY(PerlFormatEdit) PerlFormatEdits;

PerlSyntaxDiagnostics perl_lsp_syntax_diagnostics(const TSTree *tree, StrView source,
                                                   const StrView *lines, size_t count);
void perl_lsp_syntax_diagnostics_free(PerlSyntaxDiagnostics *diagnostics);
PerlSyntaxFolds perl_lsp_syntax_folds(const TSTree *tree);
PerlFormatEdits perl_lsp_format_edits(const StrView *lines, size_t count, int indent, int first, int last, Str *error);
void perl_lsp_format_edits_free(PerlFormatEdits *edits);

#ifdef __cplusplus
}
#endif
#endif
