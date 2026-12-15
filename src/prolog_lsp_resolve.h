#ifndef MEP_PROLOG_LSP_RESOLVE_H
#define MEP_PROLOG_LSP_RESOLVE_H

#include "prolog_lsp_builtin_index.h"
#include "prolog_lsp_document.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct PrologResolvedRef {
    const PrologFile *file;
    int index;
#ifdef __cplusplus
    const PrologPredicate &p() const { return file->native.predicates.items[index]; }
#endif
} PrologResolvedRef;

typedef struct {
    ARRAY(PrologResolvedRef) refs;
    ARRAY(const PrologBuiltin *) builtins;
} PrologResolved;

typedef const PrologFile *(*PrologModuleLoader)(StrView module);

PrologFiles prolog_lsp_import_files(const PrologLspDocument *doc, const PrologImport *import, StrView library_root);
bool prolog_lsp_import_brings(const PrologImport *import, StrView key);
PrologResolved prolog_lsp_resolve(const PrologLspDocument *doc, StrView name, int arity, StrView qualifier,
                                 PrologModuleLoader load_module);
void prolog_lsp_resolved_free(PrologResolved *resolved);

#ifdef __cplusplus
}
#endif
#endif
