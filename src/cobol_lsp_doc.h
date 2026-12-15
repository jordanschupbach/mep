#ifndef MEP_COBOL_LSP_DOC_H
#define MEP_COBOL_LSP_DOC_H

#include "base/array.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CobolLspDocCallText {
    Str line, name;
} CobolLspDocCallText;

typedef struct CobolLspDocText {
    StrList signature;
    ARRAY(CobolLspDocCallText) calls;
    Str using_line;
    StrList body;
} CobolLspDocText;

StrList cobol_lsp_unwrap_doc(const StrView *lines, size_t count);
CobolLspDocText cobol_lsp_split_doc(const StrView *lines, size_t count);
void cobol_lsp_doc_free(CobolLspDocText *doc);

#ifdef __cplusplus
}
#endif
#endif
