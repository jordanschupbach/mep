#ifndef MEP_LISP_LSP_PACKAGE_H
#define MEP_LISP_LSP_PACKAGE_H

#include "base/map.h"
#include "lisp_lsp_library.h"
#include "lisp_reader_tree.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct LispPackageContext {
    bool names_known, cl_user, custom_readtable;
    StrMap extra_known;
} LispPackageContext;

typedef struct LispLibraryRefs {
    StrMap packages, systems;
    StrMap local_nicknames;  // Str values
    StrList uses;            // Declaration order, including repeated packages
} LispLibraryRefs;

LispPackageContext lisp_lsp_package_context(const LispReaderTree *tree);
LispLibraryRefs lisp_lsp_library_refs(const LispReaderTree *tree);
void lisp_lsp_library_refs_free(LispLibraryRefs *refs);
/** @brief Acquires the library for these references, processing names in bytewise order. */
LispLibCachedIndex *lisp_lsp_library_for_refs(StrView path, const LispLibraryRefs *refs);

#ifdef __cplusplus
}
#endif
#endif
