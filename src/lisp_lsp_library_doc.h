#ifndef MEP_LISP_LSP_LIBRARY_DOC_H
#define MEP_LISP_LSP_LIBRARY_DOC_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Extracts argument lists from indented examples. Free with strlist_free. */
StrList lisp_lib_doc_signatures(StrView doc, StrView lower_name);
/** @brief Wraps indented examples in Markdown code blocks. Free with str_free. */
Str lisp_lib_doc_markdown(StrView doc);

#ifdef __cplusplus
}
#endif
#endif
