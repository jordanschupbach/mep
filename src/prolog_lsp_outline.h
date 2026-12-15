#ifndef MEP_PROLOG_LSP_OUTLINE_H
#define MEP_PROLOG_LSP_OUTLINE_H

#include "prolog_lsp_decl.h"
#include "prolog_lsp_source.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *kind;
    Str name, signature, summary;
    int line;
} PrologOutlineRow;
typedef ARRAY(PrologOutlineRow) PrologOutline;

typedef struct {
    Str name, detail;
    PrologRange range, selection;
    int kind, parent;
} PrologSymbol;
typedef ARRAY(PrologSymbol) PrologSymbols;

PrologOutline prolog_lsp_outline(const PrologDeclarations *file);
void prolog_lsp_outline_free(PrologOutline *outline);
PrologSymbols prolog_lsp_symbols(const PrologDeclarations *file, const PrologSource *source);
void prolog_lsp_symbols_free(PrologSymbols *symbols);

#ifdef __cplusplus
}
#endif
#endif
