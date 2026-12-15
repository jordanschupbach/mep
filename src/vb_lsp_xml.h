#ifndef MEP_VB_LSP_XML_H
#define MEP_VB_LSP_XML_H

#include "base/array.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Returned strings are owned by the caller. */
Str vb_lsp_doc_render(StrView xml);
Str vb_lsp_doc_summary(StrView xml);
Str vb_lsp_doc_first_sentence(StrView xml);
Str vb_lsp_doc_param(StrView xml, StrView name);

#ifdef __cplusplus
}
#endif

#endif
