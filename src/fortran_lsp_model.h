#ifndef MEP_FORTRAN_LSP_MODEL_H
#define MEP_FORTRAN_LSP_MODEL_H

#include "fortran_lsp_indexes.h"
#include "fortran_lsp_diagnostics.h"
#include "fortran_lsp_scope.h"
#include "fortran_lsp_symbols.h"
#include "fortran_parse_source.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FortranDeclarationModel {
    const FortranParsedSource *source;
    const StrList *lines;
    FortranModelSymbols *symbols;
    FortranModelScopes *scopes;
    FortranLspIndexes *indexes;
    void (*import_module)(void *ctx, StrView name);
    void *ctx;
} FortranDeclarationModel;

void fortran_model_resolve(const FortranDeclarationModel *model);
void fortran_model_lint(const FortranDeclarationModel *model, bool fixed, FortranDiagnostics *diagnostics);
void fortran_model_declare(const FortranDeclarationModel *model, int statement, int scope);

#ifdef __cplusplus
}
#endif
#endif
