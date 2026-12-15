#ifndef MEP_NIX_LSP_OUTLINE_H
#define MEP_NIX_LSP_OUTLINE_H

#include "base/array.h"
#include "nix_lsp_text.h"
#include "nix_parse.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct NixOutlineSymbol {
    StrView name, detail;
    int kind;  // LSP SymbolKind
    int start, end, selection_start, selection_end;
    int parent;
} NixOutlineSymbol;

typedef struct NixOutline {
    Arena arena;
    ARRAY(NixOutlineSymbol) symbols;
} NixOutline;

typedef struct NixFoldRange {
    int start_line, end_line;
    bool comment;
} NixFoldRange;

typedef ARRAY(NixFoldRange) NixFoldRanges;

// Symbol text belongs to the outline or borrows from root.
NixOutline nix_lsp_outline(NixLspText text, const NixAstNode *root);
void nix_lsp_outline_free(NixOutline *outline);

NixFoldRanges nix_lsp_folds(NixLspText text, const NixParseResult *parse);
void nix_lsp_folds_free(NixFoldRanges *folds);

#ifdef __cplusplus
}
#endif
#endif
