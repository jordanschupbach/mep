#ifndef MEP_LISP_LSP_LIBRARY_QUERY_H
#define MEP_LISP_LSP_LIBRARY_QUERY_H

#include "lisp_lsp_package.h"
#include "lisp_lsp_library_view.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct LispLibQuery {
    LispLibraryRefs refs;
    LispLibCachedIndex *entry;
    const LispLibView *view;
} LispLibQuery;

/** @brief Retains the document's library and package references. Release with lisp_lib_query_free. */
LispLibQuery lisp_lib_query(const LispReaderTree *tree, StrView path);
void lisp_lib_query_free(LispLibQuery *query);

typedef struct LispLibMethodChoice {
    const LispLibSourceDef *generic, *method;
    StrView receiver;
    StrList others;
} LispLibMethodChoice;

const LispLibSourcePackage *lisp_lib_resolve_prefix(const LispLibView *view, const LispLibraryRefs *refs, StrView prefix);
const LispLibSourcePackage *lisp_lib_symbol_package(const LispLibView *view, const LispLibraryRefs *refs,
                                                     const LispReaderNode *symbol);
bool lisp_lib_is_class(LispLibSourceKind kind);
/** @brief Returns borrowed definitions and receiver with owned alternatives. Free alternatives with strlist_free. */
LispLibMethodChoice lisp_lib_choose_method(const LispLibView *view, const LispLibraryRefs *refs,
                                         const LispReaderTree *tree, StrView pkg, StrView name, int node);

#ifdef __cplusplus
}
#endif
#endif
