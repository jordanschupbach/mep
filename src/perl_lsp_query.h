#ifndef MEP_PERL_LSP_QUERY_H
#define MEP_PERL_LSP_QUERY_H

#include "perl_lsp_completion.h"
#include "perl_lsp_help.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct PerlLspDocument PerlLspDocument;

PerlLspDocument *perl_lsp_analyze(const StrView *lines, size_t count, StrView path);
void perl_lsp_document_free(PerlLspDocument *doc);
const StrView *perl_lsp_document_lines(const PerlLspDocument *doc, size_t *count);
bool perl_lsp_is_prolog(const PerlLspDocument *doc);
Str perl_lsp_documentation(const PerlLspDocument *doc, StrView name);

typedef struct {
    StrView kind, name, qualified, signature;
    Str summary;
    int line, depth;
} PerlOutlineRow;
typedef ARRAY(PerlOutlineRow) PerlOutlineRows;

typedef struct {
    StrView name, detail;
    int kind;
    PerlLspRange range, selection;
    int parent;
} PerlSymbol;
typedef ARRAY(PerlSymbol) PerlSymbols;

typedef struct {
    Str text;
    PerlLspRange range;
} PerlHover;

typedef struct {
    Str path;
    PerlLspRange range;
} PerlLocation;
typedef ARRAY(PerlLocation) PerlLocations;

typedef struct {
    bool found;
    PerlLspRange range;
    Str placeholder;
} PerlRenameTarget;

/* Outline and symbol string views borrow the document. Free the result arrays. */
PerlOutlineRows perl_lsp_outline(const PerlLspDocument *doc);
void perl_lsp_outline_free(PerlOutlineRows *rows);
PerlSymbols perl_lsp_symbols(const PerlLspDocument *doc);
void perl_lsp_symbols_free(PerlSymbols *symbols);
PerlSyntaxDiagnostics perl_lsp_diagnostics(const PerlLspDocument *doc);
PerlSyntaxDiagnostics perl_lsp_perl_check(StrView path, const StrView *lines, size_t count);
Str perl_lsp_format_diagnostic(StrView path, const PerlSyntaxDiagnostic *diag, const char *severity);
PerlCompletions perl_lsp_complete_at(const PerlLspDocument *doc, int line, int column);
MEP_BEGIN_C_STRUCT_RETURNS
PerlHover perl_lsp_hover(const PerlLspDocument *doc, int line, int column);
MEP_END_C_STRUCT_RETURNS
PerlSignatureHelp perl_lsp_signature(const PerlLspDocument *doc, int line, int column);
PerlLocations perl_lsp_definition(const PerlLspDocument *doc, int line, int column);
void perl_lsp_locations_free(PerlLocations *locations);
PerlLspOccurrences perl_lsp_references(const PerlLspDocument *doc, int line, int column);
void perl_lsp_occurrences_free(PerlLspOccurrences *refs);
MEP_BEGIN_C_STRUCT_RETURNS
PerlRenameTarget perl_lsp_prepare_rename(const PerlLspDocument *doc, int line, int column);
MEP_END_C_STRUCT_RETURNS
PerlFormatEdits perl_lsp_rename(const PerlLspDocument *doc, int line, int column, StrView name, Str *error);
PerlSyntaxFolds perl_lsp_folds(const PerlLspDocument *doc);
void perl_lsp_folds_free(PerlSyntaxFolds *folds);

#ifdef __cplusplus
}
#endif
#endif
