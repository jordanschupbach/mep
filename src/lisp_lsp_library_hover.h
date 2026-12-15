#ifndef MEP_LISP_LSP_LIBRARY_HOVER_H
#define MEP_LISP_LSP_LIBRARY_HOVER_H

#include "lisp_lsp_library_query.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Renders the library symbol at node as owned Markdown. Release with str_free. */
Str lisp_lib_symbol_hover(const LispLibView *view, const LispLibraryRefs *refs, const LispReaderTree *tree,
                          StrView pkg, int node);
/** @brief Renders an owned Markdown description of a package prefix. Release with str_free. */
Str lisp_lib_package_hover(const LispLibView *view, const LispLibraryRefs *refs, StrView pkg, StrView written);

#ifdef __cplusplus
}
#endif
#endif
