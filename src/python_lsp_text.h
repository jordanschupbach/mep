#ifndef MEP_PYTHON_LSP_TEXT_H
#define MEP_PYTHON_LSP_TEXT_H

#include "base/str.h"

Str python_lsp_doc_summary(StrView doc, size_t limit);
Str python_lsp_hover_doc(StrView doc);
StrList python_lsp_signature_parameters(StrView signature);

#endif
