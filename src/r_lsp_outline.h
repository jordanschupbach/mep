#ifndef MEP_R_LSP_OUTLINE_H
#define MEP_R_LSP_OUTLINE_H

#include "r_lsp_parse_native.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    Str name, detail;
    RLexRange range, selection;
    int kind, parent;
} ROutlineSymbol;

typedef ARRAY(ROutlineSymbol) ROutlineSymbols;

typedef struct {
    int start_line, end_line;
    const char *kind;
} ROutlineFold;

typedef ARRAY(ROutlineFold) ROutlineFolds;

ROutlineSymbols r_lsp_symbols(const RAst *ast, const StrView *lines, size_t count);
void r_lsp_symbols_free(ROutlineSymbols *symbols);
ROutlineFolds r_lsp_folds(const RAst *ast, const StrView *lines, size_t count);
void r_lsp_folds_free(ROutlineFolds *folds);

#ifdef __cplusplus
}
#endif
#endif
