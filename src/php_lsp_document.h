#ifndef MEP_PHP_LSP_DOCUMENT_H
#define MEP_PHP_LSP_DOCUMENT_H

#include "php_lsp_navigation.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct PhpLspDocument {
    Str text;
    StrView *lines;
    size_t line_count;
    PhpTokens tokens;
    size_t *line_starts; /* One past the final line is a sentinel. */
    TSTree *tree;
    PhpIndexedFile file;
} PhpLspDocument;

PhpLspDocument *php_lsp_document_new(const StrView *lines, size_t count, StrView path);
PhpLspDocument *php_lsp_document_from_text(StrView source, StrView path);
void php_lsp_document_free(PhpLspDocument *doc);

Str php_lsp_document_doc(const PhpLspDocument *doc, StrView name);
PhpSyntaxDiagnostics php_lsp_document_diagnostics(const PhpLspDocument *doc);
PhpSyntaxFolds php_lsp_document_folds(const PhpLspDocument *doc);
size_t php_lsp_document_symbol_count(const PhpLspDocument *doc);
bool php_lsp_document_outline_at(const PhpLspDocument *doc, size_t index, PhpOutline *out);
bool php_lsp_document_symbol_at(const PhpLspDocument *doc, size_t index, PhpSymbol *out);
PhpCompletions php_lsp_document_completions(const PhpLspDocument *doc, int line, int column);
Str php_lsp_document_hover(const PhpLspDocument *doc, int line, int column, PhpLspRange *range);
PhpSignature php_lsp_document_signature(const PhpLspDocument *doc, int line, int column);
size_t php_lsp_document_definitions(const PhpLspDocument *doc, int line, int column, PhpDefinition *out, size_t capacity);
PhpReferences php_lsp_document_references(const PhpLspDocument *doc, int line, int column);
StrView php_lsp_document_prepare_rename(const PhpLspDocument *doc, int line, int column, PhpLspRange *range);
PhpTextEdits php_lsp_document_rename(const PhpLspDocument *doc, int line, int column, StrView name, Str *error);

#ifdef __cplusplus
}
#endif
#endif
