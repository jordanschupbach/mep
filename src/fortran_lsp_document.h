#ifndef MEP_FORTRAN_LSP_DOCUMENT_H
#define MEP_FORTRAN_LSP_DOCUMENT_H

#include "fortran_lsp_model.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FortranLspDocument FortranLspDocument;

typedef struct FortranDocumentImport {
    const FortranLspDocument *document;
    void *owner;
    void (*release)(void *owner);
} FortranDocumentImport;

typedef struct FortranDocumentProvider {
    void *ctx;
    /* Transfer an owned handle for a module, or return a zeroed record. */
    FortranDocumentImport (*module)(void *ctx, StrView name);
    StrList (*module_names)(void *ctx);
} FortranDocumentProvider;

struct FortranLspDocument {
    StrList lines;
    Str path;
    FortranParsedSource src;
    FortranModelSymbols syms;
    FortranModelScopes scopes;
    FortranDiagnostics diags;
    FortranLspIndexes indexes;
    StrMap imports;
    size_t *import_order;
    StrList known_modules;
};

FortranLspDocument *fortran_lsp_analyze(const StrList *lines, StrView path, const FortranDocumentProvider *provider);
void fortran_lsp_document_free(FortranLspDocument *doc);
StrView fortran_lsp_document_path(const FortranLspDocument *doc);
const FortranLspDocument *fortran_lsp_import(const FortranLspDocument *doc, StrView name);
const FortranDocumentImport *fortran_lsp_import_at(const FortranLspDocument *doc, size_t index, StrView *name);

#ifdef __cplusplus
}
#endif
#endif
