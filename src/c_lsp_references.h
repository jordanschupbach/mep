#ifndef MEP_C_LSP_REFERENCES_H
#define MEP_C_LSP_REFERENCES_H

#include "base/array.h"
#include "c_ast_fields.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CLspOccurrence {
    int line, start, end;
    bool write;
} CLspOccurrence;

typedef struct CLspOccurrences {
    StrView name;
    Str rename_blocked;
    ARRAY(CLspOccurrence) spans;
} CLspOccurrences;

// The returned name borrows from the input lines.
void c_lsp_references(const StrView *lines, size_t count, CPos cursor, CLspOccurrences *out);
void c_lsp_occurrences_free(CLspOccurrences *occurrences);

#ifdef __cplusplus
}
#endif
#endif
