#ifndef MEP_FORTRAN_LSP_MODULE_INDEX_H
#define MEP_FORTRAN_LSP_MODULE_INDEX_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FortranIndex FortranIndex;
typedef bool (*FortranVisitImport)(void *context, StrView module, const void *document);

typedef struct FortranIndexOps {
    StrList (*document_modules)(const void *document);
    void *(*analyze)(FortranIndex *index, void *context, StrView path, StrView bytes);
    void (*release)(void *document);
    const void *(*document_identity)(const void *handle);
    StrView (*document_path)(const void *document);
    bool (*visit_imports)(const void *document, FortranVisitImport visit, void *context);
} FortranIndexOps;

FortranIndex *fortran_index_new(const FortranIndexOps *ops, void *context);
void fortran_index_free(FortranIndex *index);
void fortran_index_set_root(FortranIndex *index, StrView root);
// Transfers ownership of the document handle.
void fortran_index_set_open(FortranIndex *index, StrView path, void *document);
void fortran_index_close(FortranIndex *index, StrView path);
void fortran_index_refresh(FortranIndex *index, StrView path);
size_t fortran_index_workspace_files(const FortranIndex *index);
StrList fortran_index_search_dirs(const FortranIndex *index, StrView from_path);
StrList fortran_index_names(FortranIndex *index, StrView from_path);
// Returns a borrowed handle.
void *fortran_index_find(FortranIndex *index, StrView module, StrView from_path);
bool fortran_index_stale(FortranIndex *index, const void *document);

#ifdef __cplusplus
}
#endif

#endif
