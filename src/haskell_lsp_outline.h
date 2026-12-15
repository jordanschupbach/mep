#ifndef MEP_HASKELL_LSP_OUTLINE_H
#define MEP_HASKELL_LSP_OUTLINE_H

#include "haskell_lsp_extract.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct HaskellOutlineEntry {
    const HaskellDecl *decl;
    const char *kind;
    Str summary;
    int depth;
} HaskellOutlineEntry;

typedef ARRAY(HaskellOutlineEntry) HaskellOutline;

typedef struct HaskellSymbolRange {
    int line, col, end_line, end_col;
} HaskellSymbolRange;

typedef struct HaskellSymbolEntry {
    const HaskellDecl *decl;
    int kind;  /* LSP SymbolKind value. */
    HaskellSymbolRange range, selection;
    int parent;
} HaskellSymbolEntry;

typedef ARRAY(HaskellSymbolEntry) HaskellSymbols;

/** @brief Entries borrow their declaration pointers from the table. */
HaskellOutline haskell_outline(const HaskellDeclTable *table, bool has_module);
void haskell_outline_free(HaskellOutline *outline);
HaskellSymbols haskell_symbols(const HaskellDeclTable *table, const StrView *lines, size_t count);
void haskell_symbols_free(HaskellSymbols *symbols);

#ifdef __cplusplus
}
#endif

#endif
