#ifndef MEP_OCTAVE_LSP_OUTLINE_H
#define MEP_OCTAVE_LSP_OUTLINE_H

#include "octave_lsp_ranges.h"
#include "octave_lsp_scope.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct OctaveLspOutlineInput {
    const OctaveAst *nodes;
    const OctaveTokenBuffer *tokens;
    const OctaveLspScopes *analysis;
    const int *line_starts;
    size_t line_count;
    int root;
} OctaveLspOutlineInput;

typedef struct OctaveLspNativeSymbol {
    Str name, detail;
    OctaveLspRange range, selection;
    int kind, parent;
} OctaveLspNativeSymbol;

typedef ARRAY(OctaveLspNativeSymbol) OctaveLspSymbolList;

typedef struct OctaveLspNativeFold {
    int start, end;
    bool comment;
} OctaveLspNativeFold;

typedef ARRAY(OctaveLspNativeFold) OctaveLspFoldList;

void octave_lsp_function_signature(const OctaveAst *nodes, const OctaveTokenBuffer *tokens,
                                   int index, StrView name, Str *out);
void octave_lsp_symbols(const OctaveLspOutlineInput *input, OctaveLspSymbolList *out);
void octave_lsp_symbols_free(OctaveLspSymbolList *out);
void octave_lsp_folds(const OctaveLspOutlineInput *input, const OctaveLexComment *comments,
                      size_t count, OctaveLspFoldList *out);

#ifdef __cplusplus
}
#endif
#endif
