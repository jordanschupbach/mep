#ifndef MEP_COBOL_LSP_DOCUMENT_H
#define MEP_COBOL_LSP_DOCUMENT_H

#include "cobol_lsp_unit.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CobolLspSourceUnit {
    Str path, parent;
    StrList lines;
    CobolLspParsedUnit parsed;
} CobolLspSourceUnit;

typedef struct CobolLspCachedCopy CobolLspCachedCopy;

typedef struct CobolLspSourceDocument {
    CobolLspSourceUnit own;
    StrList dirs;
    StrList resolved;  // parallel to own.parsed.copies, empty for unresolved references
    ARRAY(const CobolLspSourceUnit *) units;  // own first, then copybooks in breadth-first order
    ARRAY(CobolLspCachedCopy *) books;
} CobolLspSourceDocument;

CobolLspSourceDocument *cobol_lsp_document_parse(const StrView *lines, size_t count, StrView path,
                                                const StrView *includes, size_t include_count);
void cobol_lsp_document_free(CobolLspSourceDocument *doc);

#ifdef __cplusplus
}
#endif
#endif
