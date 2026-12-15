#ifndef MEP_CSHARP_LSP_FOLDS_H
#define MEP_CSHARP_LSP_FOLDS_H

#include "base/str.h"
#include "csharp_parse_driver.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int start_line;
    int end_line;
    const char* kind;
} CsLspFoldRecord;

typedef struct {
    CsLspFoldRecord* items;
    size_t len;
    size_t cap;
} CsLspFoldRecords;

void cs_lsp_document_folds(const CsParsedTree* tree, const void* context, size_t line_count,
                           StrView (*line)(const void*, size_t), CsLspFoldRecords* output);
void cs_lsp_free_folds(CsLspFoldRecords* folds);

#ifdef __cplusplus
}
#endif
#endif
