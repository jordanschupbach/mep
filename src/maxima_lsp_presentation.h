#ifndef MEP_MAXIMA_LSP_PRESENTATION_H
#define MEP_MAXIMA_LSP_PRESENTATION_H

#include "maxima_lex.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct MxLspHover {
    Str text;
    MxLexRange range;
    bool found;
} MxLspHover;

// Release the hover text with str_free.
MxLspHover mx_lsp_hover(const StrView *lines, size_t count, int line, int col);

typedef enum MxLspCompletionKind {
    MX_COMPLETION_FUNCTION = 3,
    MX_COMPLETION_FIELD = 5,
    MX_COMPLETION_VARIABLE = 6,
    MX_COMPLETION_KEYWORD = 14,
    MX_COMPLETION_CONSTANT = 21,
    MX_COMPLETION_OPERATOR = 24,
} MxLspCompletionKind;

typedef struct MxLspCompletion {
    StrView label, detail, documentation;
    MxLspCompletionKind kind;
} MxLspCompletion;

typedef struct MxLspCompletions {
    Arena text;
    ARRAY(MxLspCompletion) items;
    int replace_start, replace_end;
} MxLspCompletions;

MxLspCompletions mx_lsp_completions(const StrView *lines, size_t count, int line, int col);
void mx_lsp_completions_free(MxLspCompletions *result);

typedef enum MxLspSymbolKind {
    MX_SYMBOL_NAMESPACE = 3,
    MX_SYMBOL_FUNCTION = 12,
    MX_SYMBOL_VARIABLE = 13,
    MX_SYMBOL_ARRAY = 18,
    MX_SYMBOL_OPERATOR = 25,
} MxLspSymbolKind;

typedef struct MxLspSymbol {
    StrView name, detail;
    MxLexRange range, selection;
    MxLspSymbolKind kind;
    int parent;
} MxLspSymbol;

typedef struct MxLspSymbols {
    Arena text;
    ARRAY(MxLspSymbol) items;
} MxLspSymbols;

MxLspSymbols mx_lsp_symbols(const StrView *lines, size_t count);
void mx_lsp_symbols_free(MxLspSymbols *result);

#ifdef __cplusplus
}
#endif
#endif
