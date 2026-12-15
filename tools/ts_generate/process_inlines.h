#ifndef MEP_TS_GENERATE_PROCESS_INLINES_H
#define MEP_TS_GENERATE_PROCESS_INLINES_H

#include "flatten_grammar.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TsInlineSymbol {
    TsRuleSymbol symbol;
    StrView name;
} TsInlineSymbol;

typedef struct TsInlineStepId {
    size_t variable; // SIZE_MAX for a generated production.
    size_t production, step;
} TsInlineStepId;

typedef struct TsInlineEdge {
    TsInlineStepId source;
    ARRAY(size_t) productions;
} TsInlineEdge;

typedef struct TsInlineResult {
    TsFlatProductions productions;
    ARRAY(TsInlineEdge) edges;
} TsInlineResult;

void tsgen_inline_result_free(TsInlineResult *result);
// On success replaces initialized output. Step strings borrow input storage.
bool tsgen_process_inlines(const TsFlatGrammar *grammar, const TsInlineSymbol *symbols, size_t count,
                           TsInlineResult *out, Str *error);

#ifdef __cplusplus
}
#endif
#endif
