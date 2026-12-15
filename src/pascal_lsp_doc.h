#ifndef MEP_PASCAL_LSP_DOC_H
#define MEP_PASCAL_LSP_DOC_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Render a plain text or XML documentation comment as Markdown. */
Str pascal_lsp_render_doc(StrView raw);
/** Extract the first sentence from the rendered documentation. */
Str pascal_lsp_doc_summary(StrView raw);

#ifdef __cplusplus
}
#endif
#endif
