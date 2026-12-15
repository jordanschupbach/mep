#ifndef MEP_CSHARP_LSP_EDITS_H
#define MEP_CSHARP_LSP_EDITS_H

#include "base/str.h"
#include "csharp_parse_driver.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int start_line;
    int end_line;
    Str text;
} CsLspFormatEdit;

bool cs_lsp_valid_rename(StrView name);
bool cs_lsp_format_edit(const void* context, size_t count, StrView (*line)(const void*, size_t),
                        CsLspFormatEdit* edit);

typedef struct {
    CsSourceRange range;
    bool declaration;
    bool write;
} CsLspOccurrence;

typedef struct {
    CsLspOccurrence* items;
    size_t len;
    size_t cap;
    CsSourceRange target;
} CsLspOccurrences;

bool cs_lsp_occurrences(const CsParsedTree* tree, const CsPositionedNode* target, CsLspOccurrences* result);
void cs_lsp_occurrences_free(CsLspOccurrences* result);

#ifdef __cplusplus
}
#endif
#endif
