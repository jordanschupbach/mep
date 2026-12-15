#ifndef MEP_PROLOG_LSP_DOCUMENT_H
#define MEP_PROLOG_LSP_DOCUMENT_H

#include "prolog_lsp_files.h"
#include "prolog_lsp_source.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct PrologLspDocument {
    PrologSource source;
    PrologFile *decls;
} PrologLspDocument;

PrologLspDocument *prolog_lsp_document_new(const StrView *lines, size_t count, StrView path);
PrologLspDocument *prolog_lsp_document_from_text(StrView text, StrView path);
PrologFolds prolog_lsp_document_folds(const PrologLspDocument *doc);
void prolog_lsp_document_free(PrologLspDocument *doc);
TSNode prolog_lsp_document_node(const PrologLspDocument *doc, int line, int col);

#ifdef __cplusplus
}
#endif
#endif
