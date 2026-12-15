#ifndef MEP_PYTHON_DOC_FORMAT_H
#define MEP_PYTHON_DOC_FORMAT_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

// Reflow hover documentation while retaining code blocks, doctests, tables,
// and significant indentation. The caller owns the result.
Str python_doc_format(StrView text, int width);

// Formatting width in columns, allowing 40px screen margin and 20px padding.
int python_doc_columns(int requested, int screen_width, float char_width);

#ifdef __cplusplus
}
#endif

#endif
