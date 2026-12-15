#ifndef MEP_CSHARP_LSP_DOC_TEXT_H
#define MEP_CSHARP_LSP_DOC_TEXT_H

#include "base/str.h"
#include "csharp_tree_positions.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    CsTreeReadOps nodes;
    unsigned start_tag;
    unsigned name;
    unsigned attributes;
    unsigned cref;
    unsigned identifier;
    unsigned text_tokens;
    unsigned content;
} CsLspDocOps;

void cs_lsp_doc_join_lines(const void* context, size_t count, StrView (*line)(const void*, size_t), Str* out);
void cs_lsp_doc_token_value(const CsGreenNode* token, Str* out);
void cs_lsp_doc_source_text(CsGreenText source, const CsPositionedNode* node, Str* out);
void cs_lsp_doc_collapse_spaces(StrView text, Str* out);
void cs_lsp_doc_summary(const CsLspDocOps* ops, CsGreenText source, const void* declaration, Str* out);

extern const CsLspDocOps cs_lsp_documentation_ops;

#ifdef __cplusplus
}
#endif

#endif
