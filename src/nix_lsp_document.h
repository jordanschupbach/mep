#ifndef MEP_NIX_LSP_DOCUMENT_H
#define MEP_NIX_LSP_DOCUMENT_H

#include "nix_lsp_resolve.h"
#include "nix_lsp_text.h"
#include "nix_parse.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct NixLspAnalyzed {
    Str source;
    ARRAY(int) line_starts;
    NixParseResult *parse;
    NixLspIndex *index;
} NixLspAnalyzed;

typedef struct NixCheckName {
    int offset;
    Str name;
} NixCheckName;

typedef struct NixCheckResult {
    bool parse_error;
    int offset;
    Str message;
    ARRAY(NixCheckName) undefined;
} NixCheckResult;

NixLspAnalyzed *nix_lsp_analyze(const StrView *lines, size_t count, NixParseOptions options);
NixLspText nix_lsp_document_text(const NixLspAnalyzed *doc);
void nix_lsp_document_free(NixLspAnalyzed *doc);
NixCheckResult nix_lsp_check(StrView source, NixParseOptions options);
void nix_lsp_check_free(NixCheckResult *result);

#ifdef __cplusplus
}
#endif
#endif
